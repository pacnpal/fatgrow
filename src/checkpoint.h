/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#ifndef FATGROW_CHECKPOINT_H
#define FATGROW_CHECKPOINT_H

#include <stdint.h>
#include <stddef.h>

/*
 * Resume checkpoint for an in-progress grow.
 *
 * Written every N MiB during the data-move loop and once on completion of
 * each major step. Deleted at the end of a successful grow. On startup,
 * if a checkpoint exists for this volume_id we refuse to start fresh and
 * require either --resume or explicit deletion.
 *
 * Path: /var/tmp/fatgrow-<volume_id-hex>.ckpt
 */

#define FG_CKPT_MAGIC      "FGCKPT01"
#define FG_CKPT_MAGIC_LEN  8

typedef struct {
    char     magic[FG_CKPT_MAGIC_LEN];
    uint32_t volume_id;             /* BPB BS_VolID — matches resume only on same FS */
    uint32_t reserved;

    /* Old layout — used to validate that the BPB on disk is the
     * still-old boot sector, i.e. metadata phase hasn't completed yet. */
    uint32_t old_total_sec;
    uint32_t old_fat_sz;
    uint32_t old_first_data_sec;

    /* Target layout. */
    uint32_t new_total_sec;
    uint32_t new_fat_sz;
    uint32_t new_first_data_sec;

    /*
     * Move-loop cursor. Process moves source LBAs from high to low.
     *   At start: progress_low = old_first_data_sec + old_data_sectors
     *   At end of move: progress_low = old_first_data_sec
     *   metadata_done = 1 once new FATs/BPB/FSInfo/backup boot are written
     */
    uint64_t progress_low;
    uint8_t  metadata_done;
    uint8_t  pad[7];
    int64_t  updated_unix;
} fg_ckpt_t;

void fg_ckpt_path(uint32_t volume_id, char *out, size_t outsz);

/* 0 on success, 1 if no file exists, -1 on error. */
int fg_ckpt_load  (const char *path, fg_ckpt_t *out);
int fg_ckpt_save  (const char *path, const fg_ckpt_t *c);
int fg_ckpt_delete(const char *path);

#endif
