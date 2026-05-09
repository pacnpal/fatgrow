/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#include "mbr.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

int fg_mbr_read(fg_device_t *d, fg_mbr_t *out) {
    uint8_t sec[512];
    if (fg_pread(d, sec, sizeof sec, 0) != (ssize_t)sizeof sec) {
        ERR("MBR read failed: %s", strerror(errno));
        return -1;
    }
    memset(out, 0, sizeof *out);
    memcpy(out->bootcode, sec, 440);
    out->disk_signature = fg_le32(sec + 440);
    out->reserved       = fg_le16(sec + 444);
    for (int i = 0; i < MBR_PARTITIONS; i++) {
        const uint8_t *p = sec + 446 + 16 * i;
        out->parts[i].status       = p[0];
        memcpy(out->parts[i].chs_first, p + 1, 3);
        out->parts[i].type         = p[4];
        memcpy(out->parts[i].chs_last,  p + 5, 3);
        out->parts[i].lba_start    = fg_le32(p + 8);
        out->parts[i].sector_count = fg_le32(p + 12);
    }
    out->signature = fg_le16(sec + 510);
    if (out->signature != MBR_SIGNATURE) {
        DBG("MBR signature 0x%04x != 0xAA55 (no MBR or GPT-only disk)",
            out->signature);
        return 1; /* "not an MBR", but not a fatal IO error */
    }
    return 0;
}

int fg_mbr_write(fg_device_t *d, const fg_mbr_t *in) {
    uint8_t sec[512];
    memset(sec, 0, sizeof sec);
    memcpy(sec, in->bootcode, 440);
    fg_put_le32(sec + 440, in->disk_signature);
    fg_put_le16(sec + 444, in->reserved);
    for (int i = 0; i < MBR_PARTITIONS; i++) {
        uint8_t *p = sec + 446 + 16 * i;
        p[0] = in->parts[i].status;
        memcpy(p + 1, in->parts[i].chs_first, 3);
        p[4] = in->parts[i].type;
        memcpy(p + 5, in->parts[i].chs_last,  3);
        fg_put_le32(p + 8,  in->parts[i].lba_start);
        fg_put_le32(p + 12, in->parts[i].sector_count);
    }
    fg_put_le16(sec + 510, MBR_SIGNATURE);
    if (fg_pwrite(d, sec, sizeof sec, 0) != (ssize_t)sizeof sec) {
        ERR("MBR write failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

const char *fg_mbr_type_name(uint8_t t) {
    switch (t) {
        case 0x00: return "empty";
        case 0x01: return "FAT12";
        case 0x04: return "FAT16 <32M";
        case 0x05: return "Extended (CHS)";
        case 0x06: return "FAT16";
        case 0x07: return "NTFS/exFAT/HPFS";
        case 0x0B: return "FAT32 (CHS)";
        case 0x0C: return "FAT32 (LBA)";
        case 0x0E: return "FAT16 (LBA)";
        case 0x0F: return "Extended (LBA)";
        case 0x11: return "Hidden FAT12";
        case 0x12: return "Diagnostic";
        case 0x14: return "Hidden FAT16 <32M";
        case 0x16: return "Hidden FAT16";
        case 0x1B: return "Hidden FAT32 (CHS)";
        case 0x1C: return "Hidden FAT32 (LBA)";
        case 0x1E: return "Hidden FAT16 (LBA)";
        case 0x82: return "Linux swap / Solaris";
        case 0x83: return "Linux";
        case 0x8E: return "Linux LVM";
        case 0xA5: return "FreeBSD";
        case 0xA6: return "OpenBSD";
        case 0xA8: return "Apple UFS";
        case 0xAB: return "Apple Boot";
        case 0xAF: return "Apple HFS+";
        case 0xEE: return "GPT protective";
        case 0xEF: return "EFI system";
        case 0xFD: return "Linux RAID";
        default:   return "unknown";
    }
}

int fg_mbr_type_is_fat32(uint8_t t) {
    return t == 0x0B || t == 0x0C || t == 0x1B || t == 0x1C;
}
int fg_mbr_type_is_fat16(uint8_t t) {
    return t == 0x04 || t == 0x06 || t == 0x0E
        || t == 0x14 || t == 0x16 || t == 0x1E;
}
int fg_mbr_type_is_gpt_protective(uint8_t t) {
    return t == 0xEE;
}

void fg_mbr_lba_to_chs(uint32_t lba, uint8_t chs_out[3]) {
    /* Modern de-facto: 63 sec/track, 255 heads. */
    const uint32_t spt = 63u, heads = 255u;
    uint32_t spc = spt * heads;
    uint32_t cyl  = lba / spc;
    uint32_t rem  = lba % spc;
    uint32_t head = rem / spt;
    uint32_t sec  = (rem % spt) + 1u;

    if (cyl > 1023u) {
        chs_out[0] = 0xFE;
        chs_out[1] = 0xFF;
        chs_out[2] = 0xFF;
        return;
    }
    chs_out[0] = (uint8_t)head;
    chs_out[1] = (uint8_t)((sec & 0x3Fu) | ((cyl >> 2) & 0xC0u));
    chs_out[2] = (uint8_t)(cyl & 0xFFu);
}

void fg_mbr_print(const fg_mbr_t *m, uint64_t total_sectors) {
    INFO("MBR signature : 0x%04x %s",
         m->signature,
         m->signature == MBR_SIGNATURE ? "(valid)" : "(INVALID)");
    INFO("Disk signature: 0x%08x", m->disk_signature);
    INFO("Total sectors : %llu", (unsigned long long)total_sectors);
    INFO("");
    INFO("# Status Type      Start LBA      Sectors            End LBA  Description");
    for (int i = 0; i < MBR_PARTITIONS; i++) {
        const fg_mbr_part_t *p = &m->parts[i];
        if (p->type == 0 && p->sector_count == 0) {
            INFO("%d   --   0x00      --             --                 --       (empty)", i + 1);
            continue;
        }
        uint64_t end = (uint64_t)p->lba_start + p->sector_count - 1;
        INFO("%d   %s   0x%02x     %10u     %10u     %14llu  %s",
             i + 1,
             p->status == 0x80 ? "*" : " ",
             p->type,
             p->lba_start,
             p->sector_count,
             (unsigned long long)end,
             fg_mbr_type_name(p->type));
    }
}
