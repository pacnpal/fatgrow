/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#include "device.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/disk.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

/* Refuse the boot disk under any spelling. */
static int is_boot_disk(const char *p) {
    static const char *deny[] = {
        "/dev/disk0", "/dev/rdisk0",
    };
    for (size_t i = 0; i < sizeof deny / sizeof deny[0]; i++) {
        size_t n = strlen(deny[i]);
        if (strncmp(p, deny[i], n) == 0) {
            char c = p[n];
            if (c == '\0' || c == 's') return 1;
        }
    }
    return 0;
}

/* Convert /dev/diskN[sM] -> /dev/rdiskN[sM]. Other paths returned unchanged. */
static void to_raw_path(const char *in, char *out, size_t outsz) {
    if (strncmp(in, "/dev/disk", 9) == 0 && in[9] != 'r') {
        snprintf(out, outsz, "/dev/rdisk%s", in + 9);
    } else {
        snprintf(out, outsz, "%s", in);
    }
}

int fg_device_open(fg_device_t *d, const char *path, int readonly) {
    memset(d, 0, sizeof *d);
    d->fd = -1;
    d->readonly = readonly ? 1 : 0;
    snprintf(d->orig_path, sizeof d->orig_path, "%s", path);

    if (is_boot_disk(path)) {
        ERR("refusing to operate on the boot disk: %s", path);
        return -1;
    }

    struct stat st;
    if (stat(path, &st) != 0) {
        ERR("stat(%s): %s", path, strerror(errno));
        return -1;
    }
    d->is_block_device = S_ISBLK(st.st_mode) || S_ISCHR(st.st_mode);

    if (d->is_block_device) {
        to_raw_path(path, d->path, sizeof d->path);
    } else {
        snprintf(d->path, sizeof d->path, "%s", path);
    }

    int flags = readonly ? O_RDONLY : (O_RDWR | O_EXLOCK);
    d->fd = open(d->path, flags);
    if (d->fd < 0 && !readonly && (errno == EAGAIN || errno == EBUSY)) {
        /*
         * Two common causes on macOS:
         *   - EAGAIN: another fd has a shared/exclusive flock.
         *   - EBUSY:  diskarbitrationd or kernel is mid-arbitration; the
         *             raw device is "busy" even though nothing is mounted.
         *
         * Falling back to plain O_RDWR is acceptable when the user has
         * acknowledged risk via --i-have-a-backup. The whole-disk grow
         * code further refuses to proceed if any slice is mounted.
         */
        int saved = errno;
        WARN("could not get exclusive lock on %s (%s); retrying without lock.",
             d->path, strerror(saved));
        WARN("Make sure no other process is reading/writing this disk.");
        d->fd = open(d->path, O_RDWR);
    }
    if (d->fd < 0) {
        ERR("open(%s, %s): %s", d->path,
            readonly ? "O_RDONLY" : "O_RDWR|O_EXLOCK", strerror(errno));
        return -1;
    }

    if (d->is_block_device) {
        uint32_t bs = 0;
        uint64_t bc = 0;
        if (ioctl(d->fd, DKIOCGETBLOCKSIZE,  &bs) != 0 || bs == 0) {
            ERR("DKIOCGETBLOCKSIZE on %s: %s", d->path, strerror(errno));
            goto fail;
        }
        if (ioctl(d->fd, DKIOCGETBLOCKCOUNT, &bc) != 0 || bc == 0) {
            ERR("DKIOCGETBLOCKCOUNT on %s: %s", d->path, strerror(errno));
            goto fail;
        }
        d->block_size  = bs;
        d->block_count = bc;
        d->byte_size   = (uint64_t)bs * bc;
    } else {
        d->block_size  = 512;
        d->block_count = (uint64_t)st.st_size / 512;
        d->byte_size   = (uint64_t)st.st_size;
        if (d->byte_size % 512 != 0) {
            WARN("image size %llu not a multiple of 512", (unsigned long long)d->byte_size);
        }
    }

    DBG("opened %s (%s): %s in %u-byte sectors (%llu sectors, %s)",
        d->path,
        d->is_block_device ? "block" : "file",
        readonly ? "RO" : "RW",
        d->block_size,
        (unsigned long long)d->block_count,
        fg_format_bytes(d->byte_size));
    return 0;

fail:
    if (d->fd >= 0) close(d->fd);
    d->fd = -1;
    return -1;
}

void fg_device_close(fg_device_t *d) {
    if (d && d->fd >= 0) {
        close(d->fd);
        d->fd = -1;
    }
}

ssize_t fg_pread(fg_device_t *d, void *buf, size_t len, uint64_t off) {
    return pread(d->fd, buf, len, (off_t)off);
}

ssize_t fg_pwrite(fg_device_t *d, const void *buf, size_t len, uint64_t off) {
    if (d->readonly) {
        ERR("internal: pwrite on read-only fd");
        errno = EROFS;
        return -1;
    }
    return pwrite(d->fd, buf, len, (off_t)off);
}

int fg_sync(fg_device_t *d) {
    /*
     * macOS sync semantics, in priority order:
     *   - Regular files: fsync().
     *   - Block special device (rare on macOS): F_FULLFSYNC, then fsync.
     *   - Character special device (/dev/rdiskN): writes are synchronous
     *     to the driver layer, so pwrite() return = persisted-to-USB-stack.
     *     Both F_FULLFSYNC and fsync usually return ENOTTY here. Treat
     *     that as "nothing to do" — not as an error.
     */
    if (!d->is_block_device) {
        return fsync(d->fd);
    }
    if (fcntl(d->fd, F_FULLFSYNC) == 0) return 0;
    int e1 = errno;
    if (fsync(d->fd) == 0) return 0;
    int e2 = errno;
    /* Raw character devices — both calls were inapplicable. Not an error. */
    if ((e1 == ENOTTY || e1 == EINVAL || e1 == ENOTSUP) &&
        (e2 == ENOTTY || e2 == EINVAL || e2 == ENOTSUP)) {
        DBG("sync skipped on raw device (F_FULLFSYNC=%s, fsync=%s)",
            strerror(e1), strerror(e2));
        return 0;
    }
    errno = e2;
    return -1;
}
