// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stdint.h>

// iOS reads a touch's edge type from its event mask alone, and SpringBoard's edge swipes (home, unlock) fail at once
// without it. Apple's multitouch stack sets the bit for a contact's whole life; IOHIDEventDriver never does.
// Method from UniXNU/ShengHidInput NativeHidInput.cpp (BSD-2-Clause-Patent).
enum {
    ApolloTouchEventMaskTouch = 0x2,
    ApolloTouchEventMaskFromEdgeTip = 0x800,
    ApolloTouchEdgeContacts = 16,
    ApolloTouchEdgeX = 48 * 65536 / 1200, // 48 panel pixels on TB-J607F 1200x2000 panel, in IOFixed 0..1
    ApolloTouchEdgeY = 48 * 65536 / 1200,
};

struct ApolloTouchEdge {
    bool fromEdge[ApolloTouchEdgeContacts];
    uint32_t marked; // contacts that began at an edge
};

// The event mask one finger event should carry. The position decides once, when the contact begins; the lift keeps the bit.
static inline uint32_t apolloTouchEdgeMask(struct ApolloTouchEdge *edge, uint32_t index, uint32_t mask, bool touch,
                                           int32_t x, int32_t y)
{
    if (index >= ApolloTouchEdgeContacts)
        return mask;
    if (touch && (mask & ApolloTouchEventMaskTouch)) {
        edge->fromEdge[index] = x < ApolloTouchEdgeX || x > 65536 - ApolloTouchEdgeX ||
                                y < ApolloTouchEdgeY || y > 65536 - ApolloTouchEdgeY;
        edge->marked += edge->fromEdge[index];
    }
    if (edge->fromEdge[index])
        mask |= ApolloTouchEventMaskFromEdgeTip;
    if (!touch && (mask & ApolloTouchEventMaskTouch))
        edge->fromEdge[index] = false;
    return mask;
}
