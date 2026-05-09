/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#include "gpt.h"
#include "util.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int fg_gpt_present(fg_device_t *d) {
    /* "EFI PART" signature lives at the start of LBA 1. Raw character
     * devices on macOS need sector-aligned reads, so read a full sector. */
    uint32_t bps = d->block_size ? d->block_size : 512;
    uint8_t *buf = malloc(bps);
    if (!buf) return -1;
    int rc;
    if (fg_pread(d, buf, bps, bps) != (ssize_t)bps) {
        rc = -1;
    } else {
        rc = memcmp(buf, "EFI PART", 8) == 0 ? 1 : 0;
    }
    free(buf);
    return rc;
}
