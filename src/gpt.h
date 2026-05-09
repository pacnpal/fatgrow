/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#ifndef FATGROW_GPT_H
#define FATGROW_GPT_H

#include <stdint.h>
#include "device.h"

/* GPT support is stubbed in phase 1 — only enough to detect that a disk
 * is GPT (via 0xEE protective MBR). Full read/write lands in a later phase. */

int fg_gpt_present(fg_device_t *d);   /* 1 = yes, 0 = no, -1 = error */

#endif
