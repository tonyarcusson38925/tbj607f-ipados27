// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stddef.h>
#include <stdint.h>

enum { ApolloTouchSlots = 10, ApolloTouchReportBytes = 66 };

struct ApolloTouchContact {
    uint16_t x;
    uint16_t y;
};

struct ApolloTouchFrame {
    uint16_t active;
    struct ApolloTouchContact contacts[ApolloTouchSlots];
};

enum ApolloTouchReportStatus {
    ApolloTouchInvalid,
    ApolloTouchWatchdog,
    ApolloTouchEsd,
    ApolloTouchEmpty,
    ApolloTouchValid,
};

// Decode the payload after the GENI SPI address and dummy byte. Slot i
// represents controller ID i+1. An absent slot in a valid frame is released.
// A refused frame leaves the previous frame intact.
static inline enum ApolloTouchReportStatus
apolloTouchDecode(const uint8_t *report, size_t bytes, uint16_t maxX,
                  uint16_t maxY, struct ApolloTouchFrame *frame)
{
    if (!report || !frame || bytes != ApolloTouchReportBytes || !maxX || !maxY)
        return ApolloTouchInvalid;

    unsigned watchdog = 1, esd = 1;
    for (unsigned i = 0; i < 6; ++i) {
        watchdog &= report[i] == 0xfd || report[i] == 0xfe;
        esd &= report[i] == 0x77;
    }
    if (watchdog)
        return ApolloTouchWatchdog;
    if (esd)
        return ApolloTouchEsd;
    if (report[0] == 0xff && report[1] == 0xff)
        return ApolloTouchEmpty;

    struct ApolloTouchFrame next = {0, {{0, 0}}};
    for (unsigned i = 0; i < ApolloTouchSlots; ++i) {
        const uint8_t *slot = report + i * 6;
        unsigned id = slot[0] >> 3;
        unsigned status = slot[0] & 7;
        if (!id || id > ApolloTouchSlots || (status != 1 && status != 2))
            continue;

        unsigned x = ((unsigned)slot[1] << 4) | (slot[3] >> 4);
        unsigned y = ((unsigned)slot[2] << 4) | (slot[3] & 15);
        unsigned bit = 1u << (id - 1);
        if (x > maxX || y > maxY || (next.active & bit))
            return ApolloTouchInvalid;

        next.active |= bit;
        next.contacts[id - 1].x = (uint32_t)x * UINT16_MAX / maxX;
        next.contacts[id - 1].y = (uint32_t)y * UINT16_MAX / maxY;
    }

    *frame = next;
    return ApolloTouchValid;
}
