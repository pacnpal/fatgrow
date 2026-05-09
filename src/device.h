/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#ifndef FATGROW_DEVICE_H
#define FATGROW_DEVICE_H

#include <stdint.h>
#include <sys/types.h>

typedef struct {
    int      fd;
    int      readonly;
    int      is_block_device;     /* true: /dev/diskN; false: regular file */
    char     path[512];           /* normalized path actually opened */
    char     orig_path[512];      /* what the user passed */
    uint32_t block_size;          /* logical sector size, bytes */
    uint64_t block_count;         /* logical sectors */
    uint64_t byte_size;           /* block_size * block_count */
} fg_device_t;

/*
 * Open a device or image file.
 * - For "/dev/diskN" or "/dev/diskNsM" we prefer the raw character device
 *   "/dev/rdiskN..." for unbuffered access.
 * - For regular files we just stat() for the size.
 *
 * If readonly is 0 we open O_RDWR | O_EXLOCK; otherwise O_RDONLY.
 * Refuses /dev/disk0 (the boot disk) outright.
 *
 * Returns 0 on success, -1 on failure (with ERR() printed).
 */
int  fg_device_open(fg_device_t *d, const char *path, int readonly);
void fg_device_close(fg_device_t *d);

/*
 * Sector-granular read/write. byte_off must currently be a multiple of
 * block_size for raw block devices on macOS.
 */
ssize_t fg_pread (fg_device_t *d, void *buf, size_t len, uint64_t byte_off);
ssize_t fg_pwrite(fg_device_t *d, const void *buf, size_t len, uint64_t byte_off);

/* Flush buffers to media. F_FULLFSYNC on real devices; fsync on regular files. */
int fg_sync(fg_device_t *d);

#endif
