/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#ifndef FATGROW_MBR_H
#define FATGROW_MBR_H

#include <stdint.h>
#include "device.h"

#define MBR_PARTITIONS 4
#define MBR_SIGNATURE  0xAA55

typedef struct {
    uint8_t  status;          /* 0x80 = active/bootable */
    uint8_t  chs_first[3];
    uint8_t  type;
    uint8_t  chs_last[3];
    uint32_t lba_start;
    uint32_t sector_count;
} fg_mbr_part_t;

typedef struct {
    uint8_t        bootcode[440];
    uint32_t       disk_signature;
    uint16_t       reserved;
    fg_mbr_part_t  parts[MBR_PARTITIONS];
    uint16_t       signature;       /* must be 0xAA55 */
} fg_mbr_t;

int  fg_mbr_read (fg_device_t *d, fg_mbr_t *out);
int  fg_mbr_write(fg_device_t *d, const fg_mbr_t *in);

const char *fg_mbr_type_name(uint8_t type);
int         fg_mbr_type_is_fat32(uint8_t type);
int         fg_mbr_type_is_fat16(uint8_t type);
int         fg_mbr_type_is_gpt_protective(uint8_t type);  /* 0xEE */

void fg_mbr_print(const fg_mbr_t *m, uint64_t total_sectors);

/*
 * Encode an LBA into a 3-byte CHS triple per the MBR convention.
 * Uses 63 sectors/track and 255 heads (the modern de-facto standard).
 * If the LBA exceeds CHS range (cyl > 1023), writes the sentinel
 * 0xFE 0xFF 0xFF, which all modern MBR tools treat as "use LBA only."
 */
void fg_mbr_lba_to_chs(uint32_t lba, uint8_t chs_out[3]);

#endif
