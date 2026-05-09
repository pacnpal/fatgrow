/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#include "wholedisk.h"
#include "fat.h"
#include "mbr.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mount.h>

int fg_disk_any_slice_mounted(const fg_device_t *d) {
    /* Build the "/dev/disk<N>" prefix that this disk's slices would share.
     * d->path may be "/dev/rdisk4" or "/dev/disk4" — both map to slices
     * that show up in getmntinfo as "/dev/disk4s<M>". */
    char prefix[256];
    if (strncmp(d->path, "/dev/rdisk", 10) == 0) {
        snprintf(prefix, sizeof prefix, "/dev/disk%s", d->path + 10);
    } else {
        snprintf(prefix, sizeof prefix, "%s", d->path);
    }
    size_t plen = strlen(prefix);

    struct statfs *mnts = NULL;
    int n = getmntinfo(&mnts, MNT_NOWAIT);
    if (n <= 0) return 0;

    for (int i = 0; i < n; i++) {
        const char *from = mnts[i].f_mntfromname;
        if (strncmp(from, prefix, plen) == 0 && from[plen] == 's') {
            INFO("mounted slice: %s on %s", from, mnts[i].f_mntonname);
            return 1;
        }
    }
    return 0;
}

/* Parse --size into a sector count, capped by `cap_sec`. */
static int parse_slot_size(const char *s, uint64_t cap_sec, uint32_t bps,
                           uint32_t *out_sec)
{
    if (!s) return -1;
    if (strcasecmp(s, "max") == 0) {
        if (cap_sec > 0xFFFFFFFFu) {
            ERR("cap_sec %llu exceeds 32-bit MBR limit",
                (unsigned long long)cap_sec);
            return -1;
        }
        *out_sec = (uint32_t)cap_sec;
        return 0;
    }
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (end == s || v == 0) return -1;
    while (*end == ' ' || *end == '\t') end++;
    uint64_t mul = 1;
    if      (*end == 0)               mul = 1;
    else if (!strcasecmp(end, "k") || !strcasecmp(end, "kb"))   mul = 1000ull;
    else if (!strcasecmp(end, "ki") || !strcasecmp(end, "kib")) mul = 1024ull;
    else if (!strcasecmp(end, "m") || !strcasecmp(end, "mb"))   mul = 1000ull*1000;
    else if (!strcasecmp(end, "mi") || !strcasecmp(end, "mib")) mul = 1024ull*1024;
    else if (!strcasecmp(end, "g") || !strcasecmp(end, "gb"))   mul = 1000ull*1000*1000;
    else if (!strcasecmp(end, "gi") || !strcasecmp(end, "gib")) mul = 1024ull*1024*1024;
    else return -1;

    uint64_t bytes = v * mul;
    uint64_t sec   = bytes / bps;
    if (sec > cap_sec) {
        ERR("--size exceeds available capacity (%llu sec > %llu sec)",
            (unsigned long long)sec, (unsigned long long)cap_sec);
        return -1;
    }
    if (sec > 0xFFFFFFFFu) {
        ERR("--size exceeds 32-bit MBR slot limit");
        return -1;
    }
    *out_sec = (uint32_t)sec;
    return 0;
}

int fg_grow_wholedisk(fg_device_t *d, const fg_wholedisk_opts_t *opts) {
    if (!d || !opts || !opts->size_str) return -1;

    /* ----- mount check -------------------------------------------------- */
    if (fg_disk_any_slice_mounted(d)) {
        ERR("a slice of %s is currently mounted.", d->path);
        ERR("Run:  sudo diskutil unmountDisk %s", d->path);
        ERR("then re-run fatgrow.");
        return -1;
    }

    /* ----- read MBR ----------------------------------------------------- */
    fg_mbr_t mbr;
    int mr = fg_mbr_read(d, &mbr);
    if (mr < 0) return -1;
    if (mr > 0) {
        ERR("no MBR signature on %s — refusing to operate", d->path);
        return -1;
    }
    fg_mbr_print(&mbr, d->block_count);
    INFO("");

    /* ----- pick slot ---------------------------------------------------- */
    int idx = opts->force_part > 0 ? opts->force_part - 1 : -1;
    if (idx >= MBR_PARTITIONS) {
        ERR("--part %d out of range (must be 1..4)", opts->force_part);
        return -1;
    }
    if (idx < 0) {
        int found = -1;
        for (int i = 0; i < MBR_PARTITIONS; i++) {
            const fg_mbr_part_t *p = &mbr.parts[i];
            if (p->sector_count == 0) continue;
            if (fg_mbr_type_is_fat32(p->type)) {
                if (found >= 0) {
                    ERR("multiple FAT32 slots on disk; specify --part N");
                    return -1;
                }
                found = i;
            }
        }
        if (found < 0) {
            ERR("no FAT32 slot found in MBR; specify --part N or check disk");
            return -1;
        }
        idx = found;
    }
    fg_mbr_part_t *slot = &mbr.parts[idx];
    if (slot->sector_count == 0) {
        ERR("slot %d is empty", idx + 1);
        return -1;
    }
    if (!fg_mbr_type_is_fat32(slot->type)) {
        ERR("slot %d is type 0x%02x (%s), not FAT32",
            idx + 1, slot->type, fg_mbr_type_name(slot->type));
        return -1;
    }
    INFO("Target slot: %d  (start LBA %u, current size %u sec, type 0x%02x)",
         idx + 1, slot->lba_start, slot->sector_count, slot->type);

    /* ----- compute new slot size --------------------------------------- *
     * Cap = up to either disk end OR start of the next slot, whichever
     * comes first (so we never overlap a sibling). */
    uint64_t cap_end = d->block_count;
    for (int i = 0; i < MBR_PARTITIONS; i++) {
        if (i == idx) continue;
        const fg_mbr_part_t *p = &mbr.parts[i];
        if (p->sector_count == 0) continue;
        if (p->lba_start > slot->lba_start && p->lba_start < cap_end) {
            cap_end = p->lba_start;
        }
    }
    if (cap_end <= slot->lba_start) {
        ERR("internal: cap_end %llu <= slot start %u",
            (unsigned long long)cap_end, slot->lba_start);
        return -1;
    }
    uint64_t cap_sec = cap_end - slot->lba_start;

    uint32_t new_slot_sec = 0;
    if (parse_slot_size(opts->size_str, cap_sec, d->block_size, &new_slot_sec) != 0) {
        return -1;
    }

    /*
     * Three valid cases:
     *   (a) new > current  → resize MBR slot then grow FS.
     *   (b) new == current AND BPB.tot_sec < current → MBR already done
     *       on a prior run; just finish the FS grow.
     *   (c) new < current → request smaller slot (Phase 4+, refuse here).
     *   (d) new == current AND BPB.tot_sec == current → already done.
     */
    int skip_mbr_write = 0;
    if (new_slot_sec < slot->sector_count) {
        ERR("requested slot size %u < current %u (shrink not yet supported)",
            new_slot_sec, slot->sector_count);
        return -1;
    } else if (new_slot_sec == slot->sector_count) {
        skip_mbr_write = 1;
        INFO("MBR slot %d already %u sectors; will skip slot resize.",
             idx + 1, new_slot_sec);
    } else {
        INFO("New slot size: %u sectors (%s); +%u sectors absorbed from free space",
             new_slot_sec,
             fg_format_bytes((uint64_t)new_slot_sec * d->block_size),
             new_slot_sec - slot->sector_count);
    }

    /* ----- read FS BPB -------------------------------------------------- */
    fg_fat_t old_f;
    int fr = fg_fat_read(d, slot->lba_start, &old_f);
    if (fr != 0) {
        ERR("could not parse FAT BPB at LBA %u", slot->lba_start);
        return -1;
    }
    if (old_f.kind != FAT_32) {
        ERR("Phase 3 only supports FAT32; got %s", fg_fat_kind_name(old_f.kind));
        return -1;
    }

    /* ----- plan FS grow with target = new slot size -------------------- */
    fg_grow_plan_t plan;
    if (fg_grow_plan(&old_f, new_slot_sec, &plan) != 0) return -1;
    INFO("");
    INFO("======== combined slot + FS grow plan ========");
    INFO("MBR slot %d size  %15u -> %15u sectors",
         idx + 1, slot->sector_count, new_slot_sec);
    fg_grow_plan_print(&old_f, &plan);

    if (opts->fs_opts.dry_run) {
        INFO("dry run: no disk writes performed.");
        return 0;
    }

    /* ----- safety gate -------------------------------------------------- */
    if (!opts->fs_opts.have_backup_ack) {
        ERR("refusing to write without --i-have-a-backup");
        ERR("Make a byte-for-byte image first:");
        ERR("    sudo dd if=%s of=/path/to/backup.img bs=4m status=progress",
            d->orig_path);
        return -1;
    }

    /* Plus the FS-level dirty check before we touch ANY metadata. */
    int clean = 0;
    if (fg_fat_check_clean(d, &old_f, &clean) < 0) return -1;
    if (!clean && !opts->fs_opts.allow_dirty) {
        ERR("filesystem is dirty (ClnShutBit not set on FAT[1])");
        ERR("Mount + cleanly unmount it first, or pass --allow-dirty.");
        return -1;
    }

    /* ----- write MBR with grown slot (unless already done) ------------- */
    if (!skip_mbr_write) {
        uint32_t new_end_lba = slot->lba_start + new_slot_sec - 1u;
        slot->sector_count = new_slot_sec;
        fg_mbr_lba_to_chs(new_end_lba, slot->chs_last);
        /* keep status, type, chs_first, lba_start unchanged */

        if (fg_mbr_write(d, &mbr) != 0) return -1;
        if (fg_sync(d) != 0) {
            ERR("fsync after MBR write failed: %s", strerror(errno));
            return -1;
        }
        INFO("MBR slot %d resized to %u sectors and synced.", idx + 1, new_slot_sec);
    }

    /* ----- run FS grow inside the new slot ----------------------------- *
     * fg_grow_execute does its own dirty-check + backup-ack but that is
     * harmless to repeat. We pass the same opts through. */
    int rc = fg_grow_execute(d, &old_f, &plan, &opts->fs_opts);
    if (rc != 0) {
        ERR("FS grow failed AFTER MBR was rewritten.");
        ERR("Slot is now %u sectors but BPB still says %u sectors.",
            new_slot_sec, old_f.total_sectors);
        ERR("Data is intact; FS just won't fill the slot. Re-run with --resume.");
        return rc;
    }

    /* For real block devices we can issue diskutil + fsck to leave the
     * filesystem in a clean unmounted state. For image files we can't —
     * the path doesn't map to a /dev/diskN. Detect once. */
    int is_real_disk = d->is_block_device
                    && (strncmp(d->orig_path, "/dev/disk",  9) == 0
                     || strncmp(d->orig_path, "/dev/rdisk", 10) == 0);

    char user_disk[256] = {0};
    char raw_slice[256] = {0};
    if (is_real_disk) {
        if (strncmp(d->orig_path, "/dev/rdisk", 10) == 0) {
            snprintf(user_disk, sizeof user_disk, "/dev/disk%s", d->orig_path + 10);
        } else {
            snprintf(user_disk, sizeof user_disk, "%s", d->orig_path);
        }
        snprintf(raw_slice, sizeof raw_slice, "/dev/rdisk%ss%d",
                 user_disk + 9 /* strip "/dev/disk" */, idx + 1);
    }

    /*
     * Settle the filesystem state on real disks.
     *
     * macOS arbitrates the disk and may auto-mount the resized slice as
     * soon as we release our fd. A FAT volume that is currently mounted
     * has BS_boot_flags & 0x01 set on disk (the "FS_DIRTY" indicator),
     * which makes a subsequent fsck_msdos report it as dirty even though
     * the FS is fine.
     *
     * To guarantee a clean post-state:
     *   1. Close our fd so diskutil/fsck can take exclusive access.
     *   2. Force-unmount any auto-mounted slices.
     *   3. Run fsck_msdos -y on the resized slice — confirms cleanliness
     *      and clears any residual dirty bit.
     *
     * Tool failures here are warnings, not errors; on-disk FS is correct.
     */
    if (is_real_disk) {
        INFO("");
        INFO("Settling filesystem state (unmount + fsck)...");
        fg_device_close(d);  /* idempotent; main.c's later close is a no-op */

        char cmd[640];
        snprintf(cmd, sizeof cmd,
                 "/usr/sbin/diskutil unmountDisk force %s >/dev/null 2>&1",
                 user_disk);
        int u_rc = system(cmd);
        if (u_rc != 0) {
            WARN("diskutil unmountDisk force returned %d (ignoring)", u_rc);
        }

        snprintf(cmd, sizeof cmd, "/sbin/fsck_msdos -y %s", raw_slice);
        INFO("  %s", cmd);
        int f_rc = system(cmd);
        if (f_rc != 0) {
            WARN("fsck_msdos returned %d — investigate before relying on this volume",
                 f_rc);
        }
    }

    INFO("");
    INFO("Whole-disk grow complete.");
    if (is_real_disk) {
        INFO("To mount: sudo diskutil mountDisk %s   (or just unplug+replug)",
             user_disk);
    } else {
        INFO("Image file resized in place. Attach with hdiutil to verify.");
    }
    return 0;
}
