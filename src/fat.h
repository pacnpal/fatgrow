/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#ifndef FATGROW_FAT_H
#define FATGROW_FAT_H

#include <stdint.h>
#include "device.h"

typedef enum {
    FAT_INVALID = 0,
    FAT_12,
    FAT_16,
    FAT_32
} fat_kind_t;

/*
 * Microsoft-spec BPB fields, common to FAT12/16/32. Stored in native ints
 * after parsing; serialization back to little-endian on disk happens in
 * fat_write_boot_sector() (Phase 2).
 */
typedef struct {
    /* common BPB */
    uint8_t  jmp_boot[3];
    char     oem_name[9];           /* +NUL */
    uint16_t bytes_per_sec;
    uint8_t  sec_per_clus;
    uint16_t rsvd_sec_cnt;
    uint8_t  num_fats;
    uint16_t root_ent_cnt;          /* 0 on FAT32 */
    uint16_t tot_sec_16;            /* 0 on FAT32, or if > 65535 */
    uint8_t  media;
    uint16_t fat_sz_16;             /* 0 on FAT32 */
    uint16_t sec_per_trk;
    uint16_t num_heads;
    uint32_t hidd_sec;
    uint32_t tot_sec_32;            /* used on FAT32 or when tot_sec_16 == 0 */

    /* FAT32-only extended BPB (zero on FAT12/16) */
    uint32_t fat_sz_32;
    uint16_t ext_flags;
    uint16_t fs_ver;
    uint32_t root_clus;
    uint16_t fs_info;               /* sector # of FSInfo, 0 = none */
    uint16_t bk_boot_sec;           /* sector # of backup boot, 0 = none */

    /* tail bytes (we keep them so a full re-write round-trips) */
    uint8_t  drv_num;
    uint8_t  reserved1;
    uint8_t  boot_sig;              /* 0x29 if VolID/VolLab/FilSysType valid */
    uint32_t vol_id;
    char     vol_lab[12];           /* +NUL */
    char     fil_sys_type[9];       /* +NUL */
} fg_bpb_t;

typedef struct {
    uint32_t lead_sig;              /* must be 0x41615252 */
    uint32_t struct_sig;            /* must be 0x61417272 */
    uint32_t free_count;            /* 0xFFFFFFFF = unknown */
    uint32_t nxt_free;              /* 0xFFFFFFFF = unknown */
    uint32_t trail_sig;             /* must be 0xAA550000 */
    int      valid;                 /* parser populates */
} fg_fsinfo_t;

typedef struct {
    fg_bpb_t      bpb;
    fg_fsinfo_t   fsinfo;
    fat_kind_t    kind;

    /* derived */
    uint64_t      part_first_sec;   /* sector offset of partition start within image/disk */
    uint32_t      total_sectors;    /* effective: tot_sec_16 ? : tot_sec_32 */
    uint32_t      fat_size_sec;     /* effective: fat_sz_16 ? : fat_sz_32 */
    uint32_t      root_dir_sectors; /* FAT12/16 only, 0 on FAT32 */
    uint32_t      first_fat_sec;
    uint32_t      first_data_sec;
    uint32_t      data_sectors;
    uint32_t      cluster_count;    /* number of data clusters */
    uint32_t      bytes_per_cluster;
} fg_fat_t;

/*
 * Parse the BPB / FSInfo by reading from `d` at sector offset `part_first_sec`.
 * Returns 0 on success, -1 on hard failure, +1 on "not a FAT volume" so the
 * caller can keep going (e.g. probe the next slot).
 */
int  fg_fat_read(fg_device_t *d, uint64_t part_first_sec, fg_fat_t *out);

void fg_fat_print(const fg_fat_t *f);

const char *fg_fat_kind_name(fat_kind_t k);

/* ---- FAT cleanliness check ----------------------------------------------
 * On FAT16/32, the FAT[1] entry holds two status bits:
 *   FAT16:  0x8000 = ClnShutBit (set when last unmount was clean)
 *           0x4000 = HrdErrBit  (set when no I/O errors so far)
 *   FAT32:  0x08000000 = ClnShutBit
 *           0x04000000 = HrdErrBit
 *
 * Returns 0 on success and sets *clean = 1 if both bits are set, 0 if either
 * is clear. Returns -1 on read error.
 *
 * Microsoft's prose calls these "bit 31" and "bit 27" but the canonical
 * masks (per dosfstools, Linux kernel, and the spec's accompanying header)
 * are 0x08000000 and 0x04000000.
 */
#define FG_FAT16_CLN_SHUT_BIT  0x8000u
#define FG_FAT16_HRD_ERR_BIT   0x4000u
#define FG_FAT32_CLN_SHUT_BIT  0x08000000u
#define FG_FAT32_HRD_ERR_BIT   0x04000000u

int fg_fat_check_clean(fg_device_t *d, const fg_fat_t *f, int *clean);

/* ---- BPB / FSInfo / FAT writers (Phase 2) -------------------------------
 * These do read-modify-write so any reserved bytes in the boot/FSInfo
 * sectors that we did not parse are preserved exactly.
 */

/*
 * Patch the boot sector at (part_first_sec + bs_sector_offset) with the
 * mutable fields from `b`. bs_sector_offset is 0 for primary, b->bk_boot_sec
 * for the backup mirror.
 *
 * Reads the existing sector, overlays the mutable fields, writes it back.
 */
int fg_fat_write_boot_sector(fg_device_t *d, const fg_fat_t *f,
                             uint16_t bs_sector_offset);

/* Read-modify-write the FSInfo sector with new free_count and nxt_free. */
int fg_fat_write_fsinfo(fg_device_t *d, const fg_fat_t *f,
                        uint32_t free_count, uint32_t nxt_free);

/* Mirror primary boot+FSInfo+third sector to BPB.bk_boot_sec[+0,+1,+2]. */
int fg_fat_mirror_to_backup(fg_device_t *d, const fg_fat_t *f);

#endif
