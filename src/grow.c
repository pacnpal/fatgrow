/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#include "grow.h"
#include "checkpoint.h"
#include "util.h"

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Microsoft fatgen103 §3.5 FAT-size determination formula.
 * Returns required sectors per FAT. */
static uint32_t calc_fat_sz(fat_kind_t k, uint32_t disk_size_sec,
                            uint32_t rsvd_sec_cnt, uint32_t root_dir_sectors,
                            uint32_t sec_per_clus, uint32_t num_fats)
{
    uint64_t tmp1 = (uint64_t)disk_size_sec
                  - (uint64_t)rsvd_sec_cnt
                  - (uint64_t)root_dir_sectors;
    uint64_t tmp2 = (uint64_t)256 * sec_per_clus + num_fats;
    if (k == FAT_32) tmp2 /= 2;
    if (tmp2 == 0) return 0;
    return (uint32_t)((tmp1 + tmp2 - 1) / tmp2);
}

int fg_grow_plan(const fg_fat_t *old_f, uint32_t target_total_sec,
                 fg_grow_plan_t *plan)
{
    if (!old_f || !plan) return -1;
    memset(plan, 0, sizeof *plan);

    /* Phase 2 only handles FAT32 grow. FAT16 + shrink land in later phases. */
    if (old_f->kind != FAT_32) {
        ERR("Phase 2 grow supports FAT32 only; got %s",
            fg_fat_kind_name(old_f->kind));
        return -1;
    }
    if (target_total_sec <= old_f->total_sectors) {
        ERR("target %u sectors is not larger than current %u (this is a grow, not shrink)",
            target_total_sec, old_f->total_sectors);
        return -1;
    }

    plan->new_fat = *old_f;
    plan->target_total_sec = target_total_sec;

    const uint32_t rsvd       = old_f->bpb.rsvd_sec_cnt;
    const uint32_t spc        = old_f->bpb.sec_per_clus;
    const uint32_t nfat       = old_f->bpb.num_fats;
    const uint32_t root_dir_s = 0;  /* FAT32 */

    uint32_t new_fat_sz = calc_fat_sz(FAT_32, target_total_sec,
                                      rsvd, root_dir_s, spc, nfat);
    if (new_fat_sz < old_f->fat_size_sec) {
        /* Could happen if target is only slightly larger and FAT-size formula
         * rounds down. Force at least old size — we never SHRINK the FAT in
         * a grow operation. */
        new_fat_sz = old_f->fat_size_sec;
    }

    uint32_t new_first_data = rsvd + nfat * new_fat_sz;
    if (new_first_data >= target_total_sec) {
        ERR("computed FAT (%u sec/FAT × %u FATs) leaves no data region",
            new_fat_sz, nfat);
        return -1;
    }
    uint32_t new_data_sec   = target_total_sec - new_first_data;
    uint32_t new_cluster_ct = new_data_sec / spc;

    /* Sanity: must still be FAT32 (don't accidentally underflow into FAT16
     * range). FAT32 spec floor is 65525 clusters, ceiling is 0x0FFFFFF5. */
    if (new_cluster_ct < 65525u) {
        ERR("new cluster count %u would no longer be FAT32", new_cluster_ct);
        return -1;
    }
    if (new_cluster_ct > 0x0FFFFFF5u) {
        ERR("new cluster count %u exceeds FAT32 maximum 0x0FFFFFF5", new_cluster_ct);
        return -1;
    }

    /* Make sure the FAT sectors we allocated really hold all entries. */
    uint64_t fat_bytes_needed = ((uint64_t)new_cluster_ct + 2) * 4ull;
    uint64_t fat_sec_needed   = (fat_bytes_needed + old_f->bpb.bytes_per_sec - 1)
                              / old_f->bpb.bytes_per_sec;
    if (fat_sec_needed > new_fat_sz) {
        /* Should not happen if calc_fat_sz is correct, but guard anyway. */
        ERR("internal: FAT sizing mismatch (need %llu sec, have %u)",
            (unsigned long long)fat_sec_needed, new_fat_sz);
        return -1;
    }

    plan->new_fat.bpb.fat_sz_32       = new_fat_sz;
    plan->new_fat.bpb.tot_sec_32      = target_total_sec;
    plan->new_fat.bpb.tot_sec_16      = 0;
    plan->new_fat.fat_size_sec        = new_fat_sz;
    plan->new_fat.total_sectors       = target_total_sec;
    plan->new_fat.first_data_sec      = new_first_data;
    plan->new_fat.data_sectors        = new_data_sec;
    plan->new_fat.cluster_count       = new_cluster_ct;

    plan->new_fat_sz                  = new_fat_sz;
    plan->new_first_data_sec          = new_first_data;
    plan->new_cluster_count           = new_cluster_ct;
    plan->added_clusters              = new_cluster_ct - old_f->cluster_count;
    plan->delta_sec                   = (int64_t)new_first_data - (int64_t)old_f->first_data_sec;
    plan->needs_data_move             = plan->delta_sec > 0;

    return 0;
}

void fg_grow_plan_print(const fg_fat_t *old_f, const fg_grow_plan_t *plan) {
    INFO("");
    INFO("==== grow plan ====");
    INFO("Field           %15s -> %15s", "OLD", "NEW");
    INFO("total_sectors   %15u -> %15u", old_f->total_sectors, plan->new_fat.total_sectors);
    INFO("fat_sz (sec)    %15u -> %15u", old_f->fat_size_sec,  plan->new_fat_sz);
    INFO("first_data_sec  %15u -> %15u", old_f->first_data_sec, plan->new_first_data_sec);
    INFO("clusters        %15u -> %15u (+%u)",
         old_f->cluster_count, plan->new_cluster_count, plan->added_clusters);
    INFO("");
    if (plan->needs_data_move) {
        uint64_t mvbytes = (uint64_t)old_f->data_sectors
                         * old_f->bpb.bytes_per_sec;
        INFO("Data move required: %lld sectors forward (%s)",
             (long long)plan->delta_sec, fg_format_bytes(mvbytes));
        INFO("Move source : sectors [%u..%u]",
             old_f->first_data_sec,
             old_f->first_data_sec + old_f->data_sectors - 1);
        INFO("Move dest   : sectors [%u..%u]",
             plan->new_first_data_sec,
             plan->new_first_data_sec + old_f->data_sectors - 1);
    } else {
        INFO("No data move needed (FAT region already large enough).");
    }
    INFO("Added free space: %s",
         fg_format_bytes((uint64_t)plan->added_clusters
                       * old_f->bpb.sec_per_clus
                       * old_f->bpb.bytes_per_sec));
    INFO("");
}

/* ----------------- internal helpers for the move loop ----------------- */

/* Copy `chunk_sec` sectors from src_off (bytes) to dst_off (bytes) using
 * a caller-supplied scratch buffer of (chunk_sec * bps) bytes. */
static int copy_sectors(fg_device_t *d, uint8_t *buf,
                        uint64_t src_off, uint64_t dst_off, size_t bytes)
{
    if (fg_pread(d, buf, bytes, src_off) != (ssize_t)bytes) {
        ERR("move read at byte %llu failed: %s",
            (unsigned long long)src_off, strerror(errno));
        return -1;
    }
    if (fg_pwrite(d, buf, bytes, dst_off) != (ssize_t)bytes) {
        ERR("move write at byte %llu failed: %s",
            (unsigned long long)dst_off, strerror(errno));
        return -1;
    }
    return 0;
}

/* Pretty-print a progress bar to stderr. */
static void progress_bar(uint64_t done, uint64_t total) {
    if (total == 0) return;
    int pct = (int)((done * 100ull) / total);
    fprintf(stderr, "\r[move] %3d%%  (%s / %s)        ",
            pct, fg_format_bytes(done), fg_format_bytes(total));
    fflush(stderr);
}

/* ------------------------------ execute ------------------------------- */

int fg_grow_execute(fg_device_t *d, const fg_fat_t *old_f,
                    const fg_grow_plan_t *plan,
                    const fg_grow_opts_t *opts)
{
    if (!d || !old_f || !plan || !opts) return -1;

    fg_grow_plan_print(old_f, plan);

    if (opts->dry_run) {
        INFO("dry run: no disk writes performed");
        return 0;
    }

    /* ----- safety gates ------------------------------------------------- */
    if (!opts->have_backup_ack) {
        ERR("refusing to write without --i-have-a-backup");
        ERR("Make a byte-for-byte image first:");
        ERR("    sudo dd if=%s of=/path/to/backup.img bs=4m status=progress",
            d->orig_path);
        return -1;
    }

    int clean = 0;
    if (fg_fat_check_clean(d, old_f, &clean) < 0) return -1;
    if (!clean && !opts->allow_dirty) {
        ERR("filesystem is dirty (ClnShutBit not set on FAT[1])");
        ERR("Mount and cleanly unmount it first, or pass --allow-dirty.");
        return -1;
    }

    /* ----- checkpoint setup -------------------------------------------- */
    char ckpt_path[512];
    fg_ckpt_path(old_f->bpb.vol_id, ckpt_path, sizeof ckpt_path);

    fg_ckpt_t ckpt;
    int saw_ckpt = fg_ckpt_load(ckpt_path, &ckpt);
    if (saw_ckpt < 0) return -1;
    if (saw_ckpt == 0 && !opts->resume) {
        ERR("checkpoint already exists at %s", ckpt_path);
        ERR("If a previous grow was interrupted, pass --resume.");
        ERR("Otherwise delete the file and re-run.");
        return -1;
    }
    if (saw_ckpt == 1 && opts->resume) {
        ERR("--resume requested but no checkpoint at %s", ckpt_path);
        return -1;
    }

    if (saw_ckpt == 0) {
        /* Validate that on-disk geometry still matches the checkpoint. We
         * are mid-operation, so the BPB on disk still reflects the OLD
         * layout — confirm. */
        if (ckpt.old_total_sec       != old_f->total_sectors  ||
            ckpt.old_fat_sz          != old_f->fat_size_sec   ||
            ckpt.old_first_data_sec  != old_f->first_data_sec ||
            ckpt.new_total_sec       != plan->new_fat.total_sectors ||
            ckpt.new_fat_sz          != plan->new_fat_sz      ||
            ckpt.new_first_data_sec  != plan->new_first_data_sec)
        {
            ERR("checkpoint at %s does not match current device + plan", ckpt_path);
            return -1;
        }
        INFO("Resuming from checkpoint: progress_low = %llu, metadata_done = %d",
             (unsigned long long)ckpt.progress_low, ckpt.metadata_done);
    } else {
        memset(&ckpt, 0, sizeof ckpt);
        ckpt.volume_id            = old_f->bpb.vol_id;
        ckpt.old_total_sec        = old_f->total_sectors;
        ckpt.old_fat_sz           = old_f->fat_size_sec;
        ckpt.old_first_data_sec   = old_f->first_data_sec;
        ckpt.new_total_sec        = plan->new_fat.total_sectors;
        ckpt.new_fat_sz           = plan->new_fat_sz;
        ckpt.new_first_data_sec   = plan->new_first_data_sec;
        ckpt.progress_low         = (uint64_t)old_f->first_data_sec
                                  + old_f->data_sectors;
        ckpt.metadata_done        = 0;
        if (fg_ckpt_save(ckpt_path, &ckpt) < 0) return -1;
        INFO("Checkpoint at %s", ckpt_path);
    }

    /* ----- read old FAT1 into memory once ------------------------------ */
    const fg_bpb_t *b   = &old_f->bpb;
    uint32_t bps         = b->bytes_per_sec;
    uint64_t fat_bytes   = (uint64_t)old_f->fat_size_sec * bps;
    if (fat_bytes > 256ull * 1024 * 1024) {
        ERR("old FAT is %s — refusing to load > 256 MiB into RAM",
            fg_format_bytes(fat_bytes));
        return -1;
    }
    uint8_t *old_fat_buf = malloc((size_t)fat_bytes);
    if (!old_fat_buf) {
        ERR("malloc(%llu) for old FAT failed", (unsigned long long)fat_bytes);
        return -1;
    }
    uint64_t fat1_off = ((uint64_t)old_f->part_first_sec + old_f->first_fat_sec)
                      * bps;
    if (fg_pread(d, old_fat_buf, (size_t)fat_bytes, fat1_off)
            != (ssize_t)fat_bytes) {
        ERR("read of old FAT1 failed: %s", strerror(errno));
        free(old_fat_buf);
        return -1;
    }

    /* ----- data move (skip if metadata_done already) ------------------- */
    uint64_t move_low_sec  = (uint64_t)old_f->first_data_sec;
    uint64_t move_high_sec = move_low_sec + old_f->data_sectors;
    int64_t  delta         = plan->delta_sec;

    if (!ckpt.metadata_done && plan->needs_data_move) {
        size_t chunk_sec = opts->move_chunk_sec
                         ? opts->move_chunk_sec
                         : (size_t)(2 * 1024 * 1024 / bps);   /* 2 MiB */
        size_t buf_bytes = chunk_sec * (size_t)bps;
        uint8_t *buf = malloc(buf_bytes);
        if (!buf) {
            ERR("malloc(%zu) for move buffer failed", buf_bytes);
            free(old_fat_buf);
            return -1;
        }

        uint64_t high  = ckpt.progress_low; /* exclusive */
        uint64_t total = (uint64_t)old_f->data_sectors * bps;
        uint64_t moved = (move_high_sec - high) * bps;

        size_t   ckpt_every = opts->ckpt_every_sec
                            ? opts->ckpt_every_sec
                            : (size_t)(64 * 1024 * 1024 / bps); /* 64 MiB */
        uint64_t since_ckpt = 0;
        time_t   t0         = time(NULL);

        while (high > move_low_sec) {
            uint64_t want = (uint64_t)chunk_sec;
            if (want > high - move_low_sec) want = high - move_low_sec;

            uint64_t src_sec = high - want;
            uint64_t dst_sec = src_sec + (uint64_t)delta;
            uint64_t src_off = ((uint64_t)old_f->part_first_sec + src_sec) * bps;
            uint64_t dst_off = ((uint64_t)old_f->part_first_sec + dst_sec) * bps;
            size_t   bytes   = (size_t)want * bps;

            if (copy_sectors(d, buf, src_off, dst_off, bytes) < 0) {
                free(buf); free(old_fat_buf);
                return -1;
            }

            high   -= want;
            moved  += bytes;
            since_ckpt += want;

            if (opts->progress) progress_bar(moved, total);

            if (since_ckpt >= ckpt_every || high == move_low_sec) {
                if (fg_sync(d) < 0) {
                    ERR("fsync failed mid-move: %s", strerror(errno));
                    free(buf); free(old_fat_buf);
                    return -1;
                }
                ckpt.progress_low = high;
                if (fg_ckpt_save(ckpt_path, &ckpt) < 0) {
                    free(buf); free(old_fat_buf);
                    return -1;
                }
                since_ckpt = 0;
            }
        }
        if (opts->progress) {
            progress_bar(total, total);
            fprintf(stderr, "\n");
        }
        time_t t1 = time(NULL);
        INFO("Move completed in %ld seconds.", (long)(t1 - t0));
        free(buf);
    } else if (!plan->needs_data_move) {
        DBG("no data move required (delta = 0)");
    } else {
        DBG("metadata_done already set; skipping move");
    }

    /* ----- write new FATs (FAT1 then FAT2) ----------------------------- */
    uint64_t new_fat1_off = ((uint64_t)old_f->part_first_sec
                          + old_f->first_fat_sec) * bps;
    uint64_t new_fat2_off = new_fat1_off
                          + (uint64_t)plan->new_fat_sz * bps;
    uint64_t new_fat_bytes = (uint64_t)plan->new_fat_sz * bps;

    /* Write old FAT contents at the start of the new FAT region. */
    if (fg_pwrite(d, old_fat_buf, (size_t)fat_bytes, new_fat1_off)
            != (ssize_t)fat_bytes) {
        ERR("write new FAT1 (head) failed: %s", strerror(errno));
        free(old_fat_buf); return -1;
    }
    if (fg_pwrite(d, old_fat_buf, (size_t)fat_bytes, new_fat2_off)
            != (ssize_t)fat_bytes) {
        ERR("write new FAT2 (head) failed: %s", strerror(errno));
        free(old_fat_buf); return -1;
    }
    free(old_fat_buf);

    /* Zero-extend both FAT regions. */
    if (new_fat_bytes > fat_bytes) {
        uint64_t tail = new_fat_bytes - fat_bytes;
        size_t chunk = (size_t)(tail < 1ull << 20 ? tail : 1ull << 20);
        uint8_t *zero = calloc(1, chunk);
        if (!zero) {
            ERR("calloc(%zu) for zero buf failed", chunk);
            return -1;
        }
        for (int copy = 0; copy < 2; copy++) {
            uint64_t base = (copy == 0 ? new_fat1_off : new_fat2_off) + fat_bytes;
            uint64_t left = tail;
            while (left > 0) {
                size_t n = left > chunk ? chunk : (size_t)left;
                if (fg_pwrite(d, zero, n, base) != (ssize_t)n) {
                    ERR("zero-extend FAT%d at byte %llu: %s",
                        copy + 1, (unsigned long long)base, strerror(errno));
                    free(zero); return -1;
                }
                base += n;
                left -= n;
            }
        }
        free(zero);
    }

    if (fg_sync(d) < 0) {
        ERR("fsync after FAT writes failed: %s", strerror(errno));
        return -1;
    }

    /* ----- new boot sector + backup mirror + FSInfo -------------------- */
    if (fg_fat_write_boot_sector(d, &plan->new_fat, /*offset=*/0) < 0) return -1;
    if (fg_fat_mirror_to_backup(d, &plan->new_fat) < 0) return -1;

    uint32_t new_free = (old_f->fsinfo.valid && old_f->fsinfo.free_count != 0xFFFFFFFFu
                       ? old_f->fsinfo.free_count
                       : (old_f->cluster_count))
                      + plan->added_clusters;
    uint32_t new_next = old_f->cluster_count + 2;
    if (fg_fat_write_fsinfo(d, &plan->new_fat, new_free, new_next) < 0) return -1;

    if (fg_sync(d) < 0) {
        ERR("final fsync failed: %s", strerror(errno));
        return -1;
    }

    ckpt.metadata_done = 1;
    ckpt.progress_low  = move_low_sec;
    fg_ckpt_save(ckpt_path, &ckpt);
    fg_ckpt_delete(ckpt_path);

    INFO("");
    INFO("Done. Volume grown to %u sectors (%s); +%u clusters added.",
         plan->new_fat.total_sectors,
         fg_format_bytes((uint64_t)plan->new_fat.total_sectors * bps),
         plan->added_clusters);

    /* The "next step" is fsck on the relevant slice. For slice-direct
     * grow, orig_path IS the slice so the recommendation is correct.
     * For whole-disk grow, fg_grow_wholedisk runs fsck itself afterward,
     * so we must NOT print a misleading whole-disk path here. */
    int is_whole_disk = 0;
    if (strncmp(d->orig_path, "/dev/disk", 9) == 0
        || strncmp(d->orig_path, "/dev/rdisk", 10) == 0) {
        const char *tail = d->orig_path + (strncmp(d->orig_path, "/dev/r", 6) == 0 ? 10 : 9);
        is_whole_disk = 1;
        for (const char *p = tail; *p; p++) {
            if (*p == 's') { is_whole_disk = 0; break; }
        }
    }
    if (!is_whole_disk) {
        INFO("Recommended next step:");
        INFO("  sudo fsck_msdos -y %s    # verify the result", d->orig_path);
    }
    return 0;
}
