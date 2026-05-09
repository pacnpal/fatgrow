/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#include "util.h"

#include <stdio.h>
#include <stdlib.h>

log_level_t fg_loglevel = LOG_NORMAL;

void fg_logf(log_level_t lvl, const char *fmt, ...) {
    if (lvl > fg_loglevel) return;
    FILE *out = (lvl == LOG_QUIET) ? stderr : stdout;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out, fmt, ap);
    va_end(ap);
    fputc('\n', out);
}

const char *fg_format_bytes(uint64_t b) {
    /* Round-robin across N static slots so multiple calls in the same
     * printf don't alias each other. Not thread-safe, but fatgrow is
     * single-threaded. */
    static char slots[4][64];
    static unsigned next;
    char *buf = slots[next++ & 3];
    if      (b >= (uint64_t)1<<40) snprintf(buf, 64, "%.2f TiB", b / (double)((uint64_t)1<<40));
    else if (b >= (uint64_t)1<<30) snprintf(buf, 64, "%.2f GiB", b / (double)((uint64_t)1<<30));
    else if (b >= 1<<20)           snprintf(buf, 64, "%.2f MiB", b / (double)(1<<20));
    else if (b >= 1<<10)           snprintf(buf, 64, "%.2f KiB", b / (double)(1<<10));
    else                           snprintf(buf, 64, "%llu B",  (unsigned long long)b);
    return buf;
}

uint16_t fg_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
uint32_t fg_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint64_t fg_le64(const uint8_t *p) {
    return (uint64_t)fg_le32(p) | ((uint64_t)fg_le32(p + 4) << 32);
}
void fg_put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
void fg_put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
void fg_put_le64(uint8_t *p, uint64_t v) {
    fg_put_le32(p, (uint32_t)v);
    fg_put_le32(p + 4, (uint32_t)(v >> 32));
}
