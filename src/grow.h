/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#ifndef FATGROW_GROW_H
#define FATGROW_GROW_H

#include <stdint.h>
#include "device.h"
#include "fat.h"

typedef struct {
    /* Computed post-grow geometry. We carry this as a complete fg_fat_t
     * so the BPB writer can serialize directly. The fields are derived
     * by fg_grow_plan() from the old fg_fat_t plus a target size. */
    fg_fat_t  new_fat;

    /* Convenience copies pulled out of new_fat. */
    uint32_t  target_total_sec;     /* user-requested total sectors */
    uint32_t  new_fat_sz;
    uint32_t  new_first_data_sec;
    uint32_t  new_cluster_count;
    uint32_t  added_clusters;        /* new - old */
    int64_t   delta_sec;             /* new_first_data_sec - old_first_data_sec */
    int       needs_data_move;       /* delta_sec > 0 */
} fg_grow_plan_t;

typedef struct {
    int    dry_run;
    int    have_backup_ack;
    int    allow_dirty;
    int    resume;
    int    progress;
    size_t move_chunk_sec;
    size_t ckpt_every_sec;
} fg_grow_opts_t;

/*
 * Compute the post-grow geometry given an old fg_fat_t and a target total
 * sector count. Returns 0 on success, -1 if the target is unreasonable
 * (too small, no change, would overflow FAT32 cluster count, etc.).
 */
int fg_grow_plan(const fg_fat_t *old_f, uint32_t target_total_sec,
                 fg_grow_plan_t *plan);

void fg_grow_plan_print(const fg_fat_t *old_f, const fg_grow_plan_t *plan);

/*
 * Execute the planned grow. Reads old FAT1 in full into RAM, performs the
 * data move (high-to-low LBA, with checkpointing), rewrites both FATs,
 * the boot sector, the backup mirror, and FSInfo. fsync at the end.
 *
 * Returns 0 on success.
 *
 * If opts->dry_run is set, prints the plan and returns without I/O.
 * If opts->resume is set and a checkpoint exists, picks up where the
 * prior run left off.
 */
int fg_grow_execute(fg_device_t *d, const fg_fat_t *old_f,
                    const fg_grow_plan_t *plan,
                    const fg_grow_opts_t *opts);

#endif
