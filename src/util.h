/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
#ifndef FATGROW_UTIL_H
#define FATGROW_UTIL_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

typedef enum {
    LOG_QUIET = 0,
    LOG_NORMAL,
    LOG_VERBOSE,
    LOG_DEBUG
} log_level_t;

extern log_level_t fg_loglevel;

void fg_logf(log_level_t lvl, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#define INFO(...) fg_logf(LOG_NORMAL,  __VA_ARGS__)
#define VERB(...) fg_logf(LOG_VERBOSE, __VA_ARGS__)
#define DBG(...)  fg_logf(LOG_DEBUG,   __VA_ARGS__)
#define WARN(...) fg_logf(LOG_QUIET,   "WARNING: " __VA_ARGS__)
#define ERR(...)  fg_logf(LOG_QUIET,   "ERROR: "   __VA_ARGS__)

const char *fg_format_bytes(uint64_t bytes);

uint16_t fg_le16(const uint8_t *p);
uint32_t fg_le32(const uint8_t *p);
uint64_t fg_le64(const uint8_t *p);
void fg_put_le16(uint8_t *p, uint16_t v);
void fg_put_le32(uint8_t *p, uint32_t v);
void fg_put_le64(uint8_t *p, uint64_t v);

#endif
