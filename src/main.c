/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Copyright (C) 2026 pacnpal */
/*
 * fatgrow — native FAT12/16/32 grow + shrink + slot edit for macOS.
 *
 *   fatgrow --info <device-or-image>
 *   fatgrow --grow --size max --i-have-a-backup <device-or-image>
 *
 * Phase 1: --info  ✓
 * Phase 2: --grow on a FAT32 volume (slice or image)  ✓
 * Phase 3+: MBR slot resize, GPT, shrink, FAT16 grow — TODO.
 */

#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "device.h"
#include "fat.h"
#include "gpt.h"
#include "grow.h"
#include "mbr.h"
#include "util.h"
#include "wholedisk.h"

#define FATGROW_VERSION "1.0.0"

static void usage(FILE *out, const char *argv0) {
    fprintf(out,
        "fatgrow %s — FAT grow/shrink/slot-edit for macOS\n"
        "\n"
        "Usage:\n"
        "  %s --info  <device-or-image>\n"
        "  %s --grow [--size <SIZE>|max] [--dry-run]\n"
        "                          [--i-have-a-backup] [--allow-dirty]\n"
        "                          [--resume] [--no-progress]\n"
        "                          <slice-or-image>\n"
        "  %s --help | --version\n"
        "\n"
        "Options:\n"
        "  -v, --verbose          Verbose logging.\n"
        "  -d, --debug            Debug logging.\n"
        "  -q, --quiet            Suppress non-error output.\n"
        "      --part N           Force partition slot N for whole-disk inspect.\n"
        "      --size SIZE        Target size: bytes, K/M/G suffix, or 'max'.\n"
        "      --dry-run          Compute and print plan; touch nothing.\n"
        "      --i-have-a-backup  Required gate before any disk write.\n"
        "      --allow-dirty      Proceed even if FS isn't cleanly unmounted.\n"
        "      --resume           Re-enter using existing checkpoint file.\n"
        "      --no-progress      Don't print progress bar during move.\n"
        "\n"
        "Phase 2 limitations:\n"
        "  --grow only operates on FAT32 within an existing partition slot or\n"
        "  raw image. It does NOT yet resize the MBR/GPT slot itself — for a\n"
        "  whole-disk grow, edit the slot first (e.g. with fdisk -e), then\n"
        "  run fatgrow --grow on the slice.\n",
        FATGROW_VERSION, argv0, argv0, argv0);
}

typedef enum { CMD_NONE, CMD_INFO, CMD_GROW, CMD_HELP, CMD_VERSION } cmd_t;

typedef struct {
    cmd_t       cmd;
    int         force_part;
    const char *target;
    const char *size_str;        /* "max" or "<bytes>[K|M|G]" */
    int         dry_run;
    int         have_backup_ack;
    int         allow_dirty;
    int         resume;
    int         no_progress;
} opts_t;

static int parse_size(const char *s, uint64_t bytes_per_sec, uint64_t cap_bytes,
                      uint32_t *out_total_sec)
{
    if (!s) return -1;
    if (strcasecmp(s, "max") == 0) {
        *out_total_sec = (uint32_t)(cap_bytes / bytes_per_sec);
        return 0;
    }
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (end == s || v == 0) return -1;
    while (*end == ' ' || *end == '\t') end++;
    uint64_t mul = 1;
    if      (*end == 0)               mul = 1;
    else if (!strcasecmp(end, "k") || !strcasecmp(end, "kb")) mul = 1000ull;
    else if (!strcasecmp(end, "ki") || !strcasecmp(end, "kib")) mul = 1024ull;
    else if (!strcasecmp(end, "m") || !strcasecmp(end, "mb")) mul = 1000ull*1000;
    else if (!strcasecmp(end, "mi") || !strcasecmp(end, "mib")) mul = 1024ull*1024;
    else if (!strcasecmp(end, "g") || !strcasecmp(end, "gb")) mul = 1000ull*1000*1000;
    else if (!strcasecmp(end, "gi") || !strcasecmp(end, "gib")) mul = 1024ull*1024*1024;
    else return -1;
    uint64_t bytes = v * mul;
    if (bytes > cap_bytes) {
        ERR("--size %s exceeds device size (%s)", s, fg_format_bytes(cap_bytes));
        return -1;
    }
    *out_total_sec = (uint32_t)(bytes / bytes_per_sec);
    return 0;
}

static int parse_args(int argc, char **argv, opts_t *o) {
    enum {
        OPT_DRY_RUN = 256, OPT_BACKUP, OPT_DIRTY, OPT_RESUME, OPT_NOPROG,
        OPT_SIZE, OPT_PART
    };
    static const struct option longopts[] = {
        {"info",             no_argument,       0, 'I'},
        {"grow",             no_argument,       0, 'G'},
        {"help",             no_argument,       0, 'h'},
        {"version",          no_argument,       0, 'V'},
        {"verbose",          no_argument,       0, 'v'},
        {"debug",            no_argument,       0, 'd'},
        {"quiet",            no_argument,       0, 'q'},
        {"part",             required_argument, 0, OPT_PART},
        {"size",             required_argument, 0, OPT_SIZE},
        {"dry-run",          no_argument,       0, OPT_DRY_RUN},
        {"i-have-a-backup",  no_argument,       0, OPT_BACKUP},
        {"allow-dirty",      no_argument,       0, OPT_DIRTY},
        {"resume",           no_argument,       0, OPT_RESUME},
        {"no-progress",      no_argument,       0, OPT_NOPROG},
        {0, 0, 0, 0}
    };
    memset(o, 0, sizeof *o);
    o->force_part = -1;
    int c;
    while ((c = getopt_long(argc, argv, "IGhvdq", longopts, NULL)) != -1) {
        switch (c) {
            case 'I': o->cmd = CMD_INFO;    break;
            case 'G': o->cmd = CMD_GROW;    break;
            case 'h': o->cmd = CMD_HELP;    return 0;
            case 'V': o->cmd = CMD_VERSION; return 0;
            case 'v': fg_loglevel = LOG_VERBOSE; break;
            case 'd': fg_loglevel = LOG_DEBUG;   break;
            case 'q': fg_loglevel = LOG_QUIET;   break;
            case OPT_PART:    o->force_part = atoi(optarg); break;
            case OPT_SIZE:    o->size_str = optarg; break;
            case OPT_DRY_RUN: o->dry_run = 1; break;
            case OPT_BACKUP:  o->have_backup_ack = 1; break;
            case OPT_DIRTY:   o->allow_dirty = 1; break;
            case OPT_RESUME:  o->resume = 1; break;
            case OPT_NOPROG:  o->no_progress = 1; break;
            default:  return -1;
        }
    }
    if (optind < argc) o->target = argv[optind];
    return 0;
}

static int looks_like_whole_disk(const char *p) {
    const char *base = p;
    if (strncmp(p, "/dev/", 5) == 0) base = p + 5;
    if (strncmp(base, "rdisk", 5) == 0) base += 5;
    else if (strncmp(base, "disk",  4) == 0) base += 4;
    else return 0;
    if (!*base) return 0;
    for (const char *q = base; *q; q++) if (*q < '0' || *q > '9') return 0;
    return 1;
}

static int do_info(const opts_t *o) {
    fg_device_t d;
    if (fg_device_open(&d, o->target, /*readonly=*/1) != 0) return 1;

    INFO("Path          : %s", d.orig_path);
    INFO("Opened as     : %s", d.path);
    INFO("Type          : %s", d.is_block_device ? "block device" : "regular file");
    INFO("Block size    : %u", d.block_size);
    INFO("Block count   : %llu", (unsigned long long)d.block_count);
    INFO("Total size    : %s", fg_format_bytes(d.byte_size));
    INFO("");

    int rc = 0;
    int whole_disk = d.is_block_device && looks_like_whole_disk(o->target);

    if (whole_disk) {
        int gpt = fg_gpt_present(&d);
        if (gpt > 0) {
            INFO("Partition table: GPT (full GPT support lands in a later phase)");
            INFO("");
        }
        fg_mbr_t mbr;
        int mr = fg_mbr_read(&d, &mbr);
        if (mr < 0) { rc = 1; goto done; }
        if (mr > 0) {
            INFO("No valid MBR (signature missing). Skipping partition probe.");
            goto done;
        }
        fg_mbr_print(&mbr, d.block_count);
        INFO("");

        int probed = 0;
        for (int i = 0; i < MBR_PARTITIONS; i++) {
            const fg_mbr_part_t *p = &mbr.parts[i];
            if (p->sector_count == 0 || p->type == 0)        continue;
            if (fg_mbr_type_is_gpt_protective(p->type))      continue;
            if (o->force_part > 0 && (i + 1) != o->force_part) continue;

            int is_fatlike = fg_mbr_type_is_fat32(p->type)
                          || fg_mbr_type_is_fat16(p->type)
                          || p->type == 0x01;
            if (!is_fatlike && o->force_part <= 0) continue;

            INFO("--- Slot %d (type 0x%02x, %s) ---",
                 i + 1, p->type, fg_mbr_type_name(p->type));
            fg_fat_t f;
            int fr = fg_fat_read(&d, p->lba_start, &f);
            if (fr < 0) { rc = 1; INFO(""); continue; }
            if (fr > 0) {
                INFO("(no recognizable FAT BPB at LBA %u)", p->lba_start);
                INFO("");
                continue;
            }
            fg_fat_print(&f);
            INFO("");
            probed++;
        }
        if (!probed) INFO("No FAT slots found in MBR.");
    } else {
        fg_fat_t f;
        int fr = fg_fat_read(&d, 0, &f);
        if (fr < 0)      { rc = 1; goto done; }
        if (fr > 0)      {
            INFO("Not a FAT volume (boot sector signature or BPB sanity failed).");
            goto done;
        }
        fg_fat_print(&f);
    }

done:
    fg_device_close(&d);
    return rc;
}

static int do_grow(const opts_t *o) {
    if (!o->size_str) {
        ERR("--grow requires --size <SIZE>|max");
        return 64;
    }

    fg_device_t d;
    if (fg_device_open(&d, o->target, /*readonly=*/0) != 0) return 1;

    fg_grow_opts_t gopts = {
        .dry_run         = o->dry_run,
        .have_backup_ack = o->have_backup_ack,
        .allow_dirty     = o->allow_dirty,
        .resume          = o->resume,
        .progress        = !o->no_progress,
        .move_chunk_sec  = 0,
        .ckpt_every_sec  = 0,
    };

    /*
     * Auto-detect: read sector 0 and try to parse it as a FAT BPB.
     * - If it parses, this is a bare FAT volume (slice or unpartitioned image).
     * - Otherwise, try MBR. If we find a valid MBR, use the whole-disk path
     *   (works for both /dev/diskN block devices and image files containing
     *   a partition table).
     */
    fg_fat_t old_f;
    int fr = fg_fat_read(&d, 0, &old_f);

    if (fr != 0) {
        fg_mbr_t mbr_probe;
        int mr = fg_mbr_read(&d, &mbr_probe);
        if (mr == 0) {
            fg_wholedisk_opts_t wopts = {
                .force_part = o->force_part,
                .size_str   = o->size_str,
                .fs_opts    = gopts,
            };
            int rc = fg_grow_wholedisk(&d, &wopts);
            fg_device_close(&d);
            return rc == 0 ? 0 : 1;
        }
        ERR("not a FAT volume and no valid MBR at %s", d.path);
        fg_device_close(&d);
        return 1;
    }

    /* Bare FAT path (slice or unpartitioned image). */
    if (looks_like_whole_disk(o->target) && d.is_block_device) {
        ERR("looks like a whole disk but sector 0 parsed as FAT — refusing.");
        ERR("This is unusual; if intentional, target the slice instead.");
        fg_device_close(&d);
        return 1;
    }

    uint64_t cap_bytes = d.byte_size;
    uint32_t target_total_sec = 0;
    if (parse_size(o->size_str, old_f.bpb.bytes_per_sec,
                   cap_bytes, &target_total_sec) != 0) {
        ERR("could not parse --size %s", o->size_str);
        fg_device_close(&d);
        return 64;
    }

    fg_grow_plan_t plan;
    if (fg_grow_plan(&old_f, target_total_sec, &plan) != 0) {
        fg_device_close(&d);
        return 1;
    }

    int rc = fg_grow_execute(&d, &old_f, &plan, &gopts);
    fg_device_close(&d);
    return rc == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    opts_t o;
    if (parse_args(argc, argv, &o) != 0) { usage(stderr, argv[0]); return 64; }
    switch (o.cmd) {
        case CMD_HELP:    usage(stdout, argv[0]); return 0;
        case CMD_VERSION: printf("fatgrow %s\n", FATGROW_VERSION); return 0;
        case CMD_INFO:
            if (!o.target) {
                fprintf(stderr, "%s --info requires a path argument\n", argv[0]);
                return 64;
            }
            return do_info(&o);
        case CMD_GROW:
            if (!o.target) {
                fprintf(stderr, "%s --grow requires a path argument\n", argv[0]);
                return 64;
            }
            return do_grow(&o);
        case CMD_NONE:
        default:
            usage(stderr, argv[0]);
            return 64;
    }
}
