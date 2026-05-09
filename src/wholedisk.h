/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#ifndef FATGROW_WHOLEDISK_H
#define FATGROW_WHOLEDISK_H

#include "device.h"
#include "grow.h"

typedef struct {
    int        force_part;       /* -1 = auto-detect single FAT slot */
    const char *size_str;        /* "max" or N bytes/K/M/G */
    fg_grow_opts_t fs_opts;
} fg_wholedisk_opts_t;

/*
 * Whole-disk MBR-mode grow. Detects the FAT32 slot, computes a new slot
 * size that fills trailing free space (or matches --size), writes a new
 * MBR, then runs the standard fg_grow_execute() against the slot.
 *
 * `d` must be opened on the whole disk (e.g. /dev/disk4) with O_RDWR.
 * The function refuses if a slice on the same disk is mounted.
 */
int fg_grow_wholedisk(fg_device_t *d, const fg_wholedisk_opts_t *opts);

/* Returns 1 if any /dev/disk<N>s* slice of this disk is mounted, 0 if none,
 * -1 on error (errno set). The caller should then unmount before resizing. */
int fg_disk_any_slice_mounted(const fg_device_t *d);

#endif
