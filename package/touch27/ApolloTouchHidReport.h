// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include "ApolloTouchReport.h"

enum { ApolloTouchHidReportId = 3, ApolloTouchHidReportBytes = 2 + ApolloTouchSlots * 6 };

// Wire format for an ordinary HID touchscreen application collection:
// report ID, ten six-byte finger records, contact count. Each finger carries
// tip/valid, ID and little-endian X/Y in the logical range 0..32767.
static inline unsigned apolloTouchEncodeHid(const struct ApolloTouchFrame *previous,
                                           const struct ApolloTouchFrame *current,
                                           uint8_t report[ApolloTouchHidReportBytes])
{
    for (unsigned i = 0; i < ApolloTouchHidReportBytes; ++i)
        report[i] = 0;
    report[0] = ApolloTouchHidReportId;

    unsigned count = 0;
    for (unsigned phase = 0; phase < 2; ++phase) {
        unsigned tip = phase == 0;
        for (unsigned i = 0; i < ApolloTouchSlots; ++i) {
            const unsigned bit = 1u << i;
            const unsigned down = (current->active & bit) != 0;
            if (down != tip || (!tip && !(previous->active & bit)))
                continue;

            const struct ApolloTouchContact *contact =
                tip ? &current->contacts[i] : &previous->contacts[i];
            unsigned x = contact->x >> 1, y = contact->y >> 1;
            uint8_t *finger = report + 1 + count++ * 6;
            finger[0] = 2 | tip;
            finger[1] = i + 1;
            finger[2] = (uint8_t)x;
            finger[3] = (uint8_t)(x >> 8);
            finger[4] = (uint8_t)y;
            finger[5] = (uint8_t)(y >> 8);
        }
    }
    report[ApolloTouchHidReportBytes - 1] = count;
    return count;
}
