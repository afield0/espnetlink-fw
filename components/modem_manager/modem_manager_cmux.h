/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Recover an ESP reset while the BG95 is still multiplexing. Mirror
 * esp_modem CMux::deinit: close both virtual terminals before the control
 * channel. No DCE survives a CPU reset, so verify with a fresh AT exchange.
 * These fixed frames include the basic-mode length byte in their FCS. */
static inline bool mm_close_cmux(bool (*send_frame)(const uint8_t *, size_t),
                                 bool (*probe)(void))
{
    static const uint8_t disc1[] = {0xf9, 0x07, 0x53, 0x01, 0x3f, 0xf9};
    static const uint8_t disc2[] = {0xf9, 0x0b, 0x53, 0x01, 0xb8, 0xf9};
    static const uint8_t cld[] = {0xf9, 0x03, 0xef, 0x05, 0xc3, 0x01, 0xf2, 0xf9};
    static const uint8_t disc0[] = {0xf9, 0x03, 0x53, 0x01, 0xfd, 0xf9};

    if (!send_frame(disc1, sizeof(disc1)) || !send_frame(disc2, sizeof(disc2)) ||
        !send_frame(cld, sizeof(cld)))
    {
        return false;
    }
    /* Never inject another binary frame once the UART is back in AT mode. */
    return probe() || (send_frame(disc0, sizeof(disc0)) && probe());
}
