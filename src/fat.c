/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#include "fat.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FSINFO_LEAD_SIG    0x41615252u
#define FSINFO_STRUCT_SIG  0x61417272u
#define FSINFO_TRAIL_SIG   0xAA550000u
#define BS_55AA            0xAA55

/*
 * Microsoft "FAT Type Determination" rule (FAT spec):
 *   if (cluster_count <  4085)  -> FAT12
 *   if (cluster_count <  65525) -> FAT16
 *   else                        -> FAT32
 * The boot sector's filesystem-type string is informational only.
 */
static fat_kind_t classify(uint32_t cluster_count) {
    if (cluster_count <  4085u)  return FAT_12;
    if (cluster_count < 65525u)  return FAT_16;
    return FAT_32;
}

const char *fg_fat_kind_name(fat_kind_t k) {
    switch (k) {
        case FAT_12: return "FAT12";
        case FAT_16: return "FAT16";
        case FAT_32: return "FAT32";
        default:     return "invalid";
    }
}

static int parse_fsinfo(fg_device_t *d, const fg_bpb_t *b,
                        uint64_t part_first_sec, fg_fsinfo_t *out)
{
    memset(out, 0, sizeof *out);
    if (b->fs_info == 0 || b->fs_info == 0xFFFF) return 0;

    uint8_t sec[512];
    uint64_t off = (part_first_sec + b->fs_info) * (uint64_t)b->bytes_per_sec;
    if (fg_pread(d, sec, sizeof sec, off) != (ssize_t)sizeof sec) {
        WARN("FSInfo read failed: %s", strerror(errno));
        return 0;
    }
    out->lead_sig    = fg_le32(sec + 0);
    out->struct_sig  = fg_le32(sec + 484);
    out->free_count  = fg_le32(sec + 488);
    out->nxt_free    = fg_le32(sec + 492);
    out->trail_sig   = fg_le32(sec + 508);
    out->valid = (out->lead_sig   == FSINFO_LEAD_SIG &&
                  out->struct_sig == FSINFO_STRUCT_SIG &&
                  out->trail_sig  == FSINFO_TRAIL_SIG);
    if (!out->valid) {
        DBG("FSInfo at sector %u has bad signatures (0x%08x / 0x%08x / 0x%08x)",
            b->fs_info, out->lead_sig, out->struct_sig, out->trail_sig);
    }
    return 0;
}

int fg_fat_read(fg_device_t *d, uint64_t part_first_sec, fg_fat_t *out) {
    memset(out, 0, sizeof *out);
    out->part_first_sec = part_first_sec;

    /* Boot sector is 512 bytes regardless of bytes_per_sec — we re-read at
     * the device's actual sector size only if we discover a larger one. */
    uint8_t sec[512];
    uint64_t off = part_first_sec * 512ull;
    if (fg_pread(d, sec, sizeof sec, off) != (ssize_t)sizeof sec) {
        ERR("FAT boot sector read failed: %s", strerror(errno));
        return -1;
    }

    /* sanity: 0x55 0xAA at end */
    uint16_t bs55aa = fg_le16(sec + 510);
    if (bs55aa != BS_55AA) {
        DBG("not a FAT boot sector (0xAA55 missing at offset 510)");
        return 1;
    }

    fg_bpb_t *b = &out->bpb;
    memcpy(b->jmp_boot, sec + 0, 3);
    memcpy(b->oem_name, sec + 3, 8);  b->oem_name[8] = 0;
    b->bytes_per_sec = fg_le16(sec + 11);
    b->sec_per_clus  = sec[13];
    b->rsvd_sec_cnt  = fg_le16(sec + 14);
    b->num_fats      = sec[16];
    b->root_ent_cnt  = fg_le16(sec + 17);
    b->tot_sec_16    = fg_le16(sec + 19);
    b->media         = sec[21];
    b->fat_sz_16     = fg_le16(sec + 22);
    b->sec_per_trk   = fg_le16(sec + 24);
    b->num_heads     = fg_le16(sec + 26);
    b->hidd_sec      = fg_le32(sec + 28);
    b->tot_sec_32    = fg_le32(sec + 32);

    /* sanity */
    if (b->bytes_per_sec == 0 || (b->bytes_per_sec & (b->bytes_per_sec - 1))) {
        DBG("BPB bytes_per_sec %u not a power of two", b->bytes_per_sec);
        return 1;
    }
    if (b->sec_per_clus == 0 || (b->sec_per_clus & (b->sec_per_clus - 1))) {
        DBG("BPB sec_per_clus %u not a power of two", b->sec_per_clus);
        return 1;
    }
    if (b->num_fats == 0 || b->num_fats > 2) {
        WARN("BPB num_fats=%u (typical: 1 or 2)", b->num_fats);
    }

    /* Decide FAT type provisionally so we know whether to parse extended BPB. */
    out->total_sectors = b->tot_sec_16 ? b->tot_sec_16 : b->tot_sec_32;
    out->fat_size_sec  = b->fat_sz_16  ? b->fat_sz_16  : 0; /* will refresh if FAT32 */

    out->root_dir_sectors =
        (uint32_t)(((uint32_t)b->root_ent_cnt * 32u
                    + b->bytes_per_sec - 1u) / b->bytes_per_sec);

    /* FAT32 if root_ent_cnt == 0 and fat_sz_16 == 0 — we read the extended BPB. */
    if (b->root_ent_cnt == 0 && b->fat_sz_16 == 0) {
        b->fat_sz_32   = fg_le32(sec + 36);
        b->ext_flags   = fg_le16(sec + 40);
        b->fs_ver      = fg_le16(sec + 42);
        b->root_clus   = fg_le32(sec + 44);
        b->fs_info     = fg_le16(sec + 48);
        b->bk_boot_sec = fg_le16(sec + 50);
        b->drv_num     = sec[64];
        b->reserved1   = sec[65];
        b->boot_sig    = sec[66];
        b->vol_id      = fg_le32(sec + 67);
        memcpy(b->vol_lab,      sec + 71, 11); b->vol_lab[11]    = 0;
        memcpy(b->fil_sys_type, sec + 82, 8);  b->fil_sys_type[8] = 0;
        out->fat_size_sec = b->fat_sz_32;
    } else {
        b->drv_num     = sec[36];
        b->reserved1   = sec[37];
        b->boot_sig    = sec[38];
        b->vol_id      = fg_le32(sec + 39);
        memcpy(b->vol_lab,      sec + 43, 11); b->vol_lab[11]    = 0;
        memcpy(b->fil_sys_type, sec + 54, 8);  b->fil_sys_type[8] = 0;
    }

    out->first_fat_sec  = b->rsvd_sec_cnt;
    out->first_data_sec = (uint32_t)(b->rsvd_sec_cnt
                          + (uint32_t)b->num_fats * out->fat_size_sec
                          + out->root_dir_sectors);

    if (out->total_sectors < out->first_data_sec) {
        DBG("BPB nonsense: total_sec %u < first_data_sec %u",
            out->total_sectors, out->first_data_sec);
        return 1;
    }
    out->data_sectors      = out->total_sectors - out->first_data_sec;
    out->cluster_count     = out->data_sectors / b->sec_per_clus;
    out->bytes_per_cluster = (uint32_t)b->sec_per_clus * b->bytes_per_sec;
    out->kind              = classify(out->cluster_count);

    if (out->kind == FAT_32) {
        if (parse_fsinfo(d, b, part_first_sec, &out->fsinfo) < 0) {
            return -1;
        }
    }
    return 0;
}

/* ---------------- cleanliness check (FAT[1] flag bits) ----------------- */

int fg_fat_check_clean(fg_device_t *d, const fg_fat_t *f, int *clean) {
    if (!clean) return -1;
    *clean = 0;

    if (f->kind == FAT_12) {
        WARN("clean check on FAT12 not implemented; assuming clean");
        *clean = 1;
        return 0;
    }

    /* Raw character devices on macOS (/dev/rdiskN) require I/O lengths
     * to be a multiple of the device sector size. The FAT[1] entry sits
     * within sector 0 of FAT1 (at byte offset 2 for FAT16, 4 for FAT32),
     * so just read the whole first FAT sector and index into it. */
    uint32_t bps = f->bpb.bytes_per_sec;
    uint64_t fat1_sec_byte = (uint64_t)(f->part_first_sec + f->first_fat_sec)
                            * bps;
    uint8_t *buf = malloc(bps);
    if (!buf) {
        ERR("malloc(%u) for FAT sector failed", bps);
        return -1;
    }
    if (fg_pread(d, buf, bps, fat1_sec_byte) != (ssize_t)bps) {
        ERR("FAT[1] sector read failed: %s", strerror(errno));
        free(buf);
        return -1;
    }

    if (f->kind == FAT_16) {
        uint16_t v = fg_le16(buf + 2);
        *clean = (v & FG_FAT16_CLN_SHUT_BIT) ? 1 : 0;
        DBG("FAT16 cluster-1 entry = 0x%04x; clean=%d", v, *clean);
    } else {
        uint32_t v = fg_le32(buf + 4);
        *clean = (v & FG_FAT32_CLN_SHUT_BIT) ? 1 : 0;
        DBG("FAT32 cluster-1 entry = 0x%08x; clean=%d", v, *clean);
    }
    free(buf);
    return 0;
}

/* ---------------- BPB / FSInfo writers (read-modify-write) ------------- */

int fg_fat_write_boot_sector(fg_device_t *d, const fg_fat_t *f,
                             uint16_t bs_sector_offset)
{
    const fg_bpb_t *b = &f->bpb;
    uint64_t off = (f->part_first_sec + bs_sector_offset)
                 * (uint64_t)b->bytes_per_sec;

    /* Read-modify-write: keeps boot code & any reserved bytes intact. */
    uint8_t sec[512];
    if (fg_pread(d, sec, sizeof sec, off) != (ssize_t)sizeof sec) {
        ERR("boot-sector read at sec %llu failed: %s",
            (unsigned long long)(f->part_first_sec + bs_sector_offset),
            strerror(errno));
        return -1;
    }

    /* Patch only the BPB fields we manage. We trust f->bpb.* to be the
     * post-grow values. */
    fg_put_le16(sec + 11, b->bytes_per_sec);
    sec[13] = b->sec_per_clus;
    fg_put_le16(sec + 14, b->rsvd_sec_cnt);
    sec[16] = b->num_fats;
    fg_put_le16(sec + 17, b->root_ent_cnt);
    fg_put_le16(sec + 19, b->tot_sec_16);
    sec[21] = b->media;
    fg_put_le16(sec + 22, b->fat_sz_16);
    fg_put_le16(sec + 24, b->sec_per_trk);
    fg_put_le16(sec + 26, b->num_heads);
    fg_put_le32(sec + 28, b->hidd_sec);
    fg_put_le32(sec + 32, b->tot_sec_32);

    if (f->kind == FAT_32) {
        fg_put_le32(sec + 36, b->fat_sz_32);
        fg_put_le16(sec + 40, b->ext_flags);
        fg_put_le16(sec + 42, b->fs_ver);
        fg_put_le32(sec + 44, b->root_clus);
        fg_put_le16(sec + 48, b->fs_info);
        fg_put_le16(sec + 50, b->bk_boot_sec);
        /* offsets 52..63 reserved; do not touch */
        sec[64] = b->drv_num;
        sec[65] = b->reserved1;
        sec[66] = b->boot_sig;
        fg_put_le32(sec + 67, b->vol_id);
        memcpy(sec + 71, b->vol_lab, 11);
        memcpy(sec + 82, b->fil_sys_type, 8);
    } else {
        sec[36] = b->drv_num;
        sec[37] = b->reserved1;
        sec[38] = b->boot_sig;
        fg_put_le32(sec + 39, b->vol_id);
        memcpy(sec + 43, b->vol_lab, 11);
        memcpy(sec + 54, b->fil_sys_type, 8);
    }

    /* Make sure 0x55 0xAA is intact (paranoia). */
    fg_put_le16(sec + 510, BS_55AA);

    if (fg_pwrite(d, sec, sizeof sec, off) != (ssize_t)sizeof sec) {
        ERR("boot-sector write at sec %llu failed: %s",
            (unsigned long long)(f->part_first_sec + bs_sector_offset),
            strerror(errno));
        return -1;
    }
    return 0;
}

int fg_fat_write_fsinfo(fg_device_t *d, const fg_fat_t *f,
                        uint32_t free_count, uint32_t nxt_free)
{
    if (f->kind != FAT_32 || f->bpb.fs_info == 0 || f->bpb.fs_info == 0xFFFF) {
        DBG("no FSInfo to update; skipping");
        return 0;
    }
    uint64_t off = (f->part_first_sec + f->bpb.fs_info)
                 * (uint64_t)f->bpb.bytes_per_sec;

    uint8_t sec[512];
    if (fg_pread(d, sec, sizeof sec, off) != (ssize_t)sizeof sec) {
        ERR("FSInfo read failed: %s", strerror(errno));
        return -1;
    }

    /* If signatures are missing/wrong, write them fresh — the caller has
     * already verified the rest of the FS. */
    fg_put_le32(sec + 0,   FSINFO_LEAD_SIG);
    fg_put_le32(sec + 484, FSINFO_STRUCT_SIG);
    fg_put_le32(sec + 488, free_count);
    fg_put_le32(sec + 492, nxt_free);
    fg_put_le32(sec + 508, FSINFO_TRAIL_SIG);

    if (fg_pwrite(d, sec, sizeof sec, off) != (ssize_t)sizeof sec) {
        ERR("FSInfo write failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

int fg_fat_mirror_to_backup(fg_device_t *d, const fg_fat_t *f) {
    if (f->kind != FAT_32 || f->bpb.bk_boot_sec == 0
                          || f->bpb.bk_boot_sec == 0xFFFF) {
        DBG("no backup boot region configured; skipping mirror");
        return 0;
    }
    uint16_t bps = f->bpb.bytes_per_sec;
    uint64_t src_off = f->part_first_sec * (uint64_t)bps;
    uint64_t dst_off = (f->part_first_sec + f->bpb.bk_boot_sec) * (uint64_t)bps;

    /* Mirror 3 sectors: boot sector, FSInfo, third sector. */
    uint8_t buf[512];
    for (int i = 0; i < 3; i++) {
        if (fg_pread(d, buf, sizeof buf, src_off + (uint64_t)i * bps)
                != (ssize_t)sizeof buf) {
            ERR("backup-mirror read sector %d failed: %s", i, strerror(errno));
            return -1;
        }
        if (fg_pwrite(d, buf, sizeof buf, dst_off + (uint64_t)i * bps)
                != (ssize_t)sizeof buf) {
            ERR("backup-mirror write sector %d failed: %s", i, strerror(errno));
            return -1;
        }
    }
    return 0;
}

void fg_fat_print(const fg_fat_t *f) {
    const fg_bpb_t *b = &f->bpb;
    INFO("Filesystem    : %s", fg_fat_kind_name(f->kind));
    INFO("OEM           : %.8s", b->oem_name);
    INFO("Volume label  : %.11s", b->vol_lab);
    INFO("Volume ID     : 0x%08x", b->vol_id);
    INFO("Bytes/sector  : %u", b->bytes_per_sec);
    INFO("Sec/cluster   : %u  (%s/cluster)",
         b->sec_per_clus, fg_format_bytes(f->bytes_per_cluster));
    INFO("Reserved sec  : %u", b->rsvd_sec_cnt);
    INFO("Num FATs      : %u", b->num_fats);
    INFO("Root entries  : %u", b->root_ent_cnt);
    INFO("Total sectors : %u (%s)",
         f->total_sectors,
         fg_format_bytes((uint64_t)f->total_sectors * b->bytes_per_sec));
    INFO("FAT size sec  : %u (%s each, %u FATs)",
         f->fat_size_sec,
         fg_format_bytes((uint64_t)f->fat_size_sec * b->bytes_per_sec),
         b->num_fats);
    INFO("First FAT sec : %u", f->first_fat_sec);
    INFO("First data sec: %u", f->first_data_sec);
    INFO("Data sectors  : %u (%s)",
         f->data_sectors,
         fg_format_bytes((uint64_t)f->data_sectors * b->bytes_per_sec));
    INFO("Clusters      : %u", f->cluster_count);
    if (f->kind == FAT_32) {
        INFO("Root cluster  : %u", b->root_clus);
        INFO("FSInfo sector : %u%s",
             b->fs_info, b->fs_info ? "" : " (none)");
        INFO("Backup boot   : sector %u%s",
             b->bk_boot_sec, b->bk_boot_sec ? "" : " (none)");
        if (b->fs_info && f->fsinfo.valid) {
            INFO("FSInfo free   : %u clusters%s",
                 f->fsinfo.free_count,
                 f->fsinfo.free_count == 0xFFFFFFFFu ? " (unknown)" : "");
            INFO("FSInfo next   : %u%s",
                 f->fsinfo.nxt_free,
                 f->fsinfo.nxt_free == 0xFFFFFFFFu ? " (unknown)" : "");
        } else if (b->fs_info) {
            INFO("FSInfo        : present but signatures invalid");
        }
    }
}
