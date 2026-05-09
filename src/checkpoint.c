/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#include "checkpoint.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void fg_ckpt_path(uint32_t volume_id, char *out, size_t outsz) {
    snprintf(out, outsz, "/var/tmp/fatgrow-%08x.ckpt", volume_id);
}

int fg_ckpt_load(const char *path, fg_ckpt_t *out) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        if (errno == ENOENT) return 1;
        ERR("open(%s): %s", path, strerror(errno));
        return -1;
    }
    ssize_t n = read(fd, out, sizeof *out);
    close(fd);
    if (n != (ssize_t)sizeof *out) {
        ERR("checkpoint %s: short read (%zd / %zu bytes)",
            path, n, sizeof *out);
        return -1;
    }
    if (memcmp(out->magic, FG_CKPT_MAGIC, FG_CKPT_MAGIC_LEN) != 0) {
        ERR("checkpoint %s: bad magic", path);
        return -1;
    }
    return 0;
}

int fg_ckpt_save(const char *path, const fg_ckpt_t *c) {
    char tmp[640];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) { ERR("open(%s): %s", tmp, strerror(errno)); return -1; }

    /* Mutable copy so we can stamp updated_unix without breaking const. */
    fg_ckpt_t copy = *c;
    memcpy(copy.magic, FG_CKPT_MAGIC, FG_CKPT_MAGIC_LEN);
    copy.updated_unix = (int64_t)time(NULL);

    ssize_t n = write(fd, &copy, sizeof copy);
    if (n != (ssize_t)sizeof copy) {
        ERR("write(%s): %s", tmp, strerror(errno));
        close(fd); unlink(tmp); return -1;
    }
    if (fsync(fd) != 0) {
        ERR("fsync(%s): %s", tmp, strerror(errno));
        close(fd); unlink(tmp); return -1;
    }
    close(fd);
    if (rename(tmp, path) != 0) {
        ERR("rename(%s -> %s): %s", tmp, path, strerror(errno));
        unlink(tmp); return -1;
    }
    return 0;
}

int fg_ckpt_delete(const char *path) {
    if (unlink(path) != 0 && errno != ENOENT) {
        ERR("unlink(%s): %s", path, strerror(errno));
        return -1;
    }
    return 0;
}
