# Changelog

All notable changes to fatgrow are documented here.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.0.0] — 2026-05-09

### Added

- **Phase 1: read-only inspection** (`fatgrow --info <target>`).
  Prints MBR partition table for whole disks, FAT12/16/32 BPB + FSInfo for
  bare-FAT slices and raw image files.
- **Phase 2: bare-FAT32 grow** (`fatgrow --grow --size <SIZE> <slice|image>`).
  Computes new geometry per Microsoft fatgen103 §3.5 FAT-size formula,
  moves data from high-LBA to low-LBA, extends both FAT copies, rewrites
  BPB / FSInfo / backup boot sector. Cluster numbers stay constant during
  the grow (no directory-entry rewriting needed).
- **Phase 3: combined MBR-slot + FAT32 grow** (`fatgrow --grow --size max
  /dev/diskN`). Resizes the MBR slot to absorb trailing free space, then
  runs the FS grow inside the new larger slot. Preserves CHS encoding
  conventions (writes 0xFE 0xFF 0xFF sentinel for LBAs > CHS range).
- Resume checkpoint at `/var/tmp/fatgrow-<volid>.ckpt`. Updated every
  64 MiB during the data-move phase. `--resume` re-enters the operation
  from the last persisted progress cursor.
- Safety gates: refuses to write without `--i-have-a-backup`, refuses to
  grow when target ≤ current size, refuses dirty filesystems unless
  `--allow-dirty` is passed (FAT16 ClnShutBit + FAT32 ClnShutBit at
  cluster 1's FAT entry, bit mask 0x08000000), refuses whole-disk grow
  when any slice is currently mounted.
- macOS-native I/O: `DKIOCGETBLOCKSIZE`/`DKIOCGETBLOCKCOUNT` ioctls,
  `pread`/`pwrite` on `/dev/rdiskN`, `O_EXLOCK` for advisory exclusion,
  graceful EBUSY/EAGAIN fallback for kernel-arbitration races.
- Post-grow auto-cleanup: `diskutil unmountDisk force` + `fsck_msdos -y`
  run automatically at the end of every successful real-disk grow, so
  the user sees a guaranteed-clean post-state without manual remount
  cycles.
- End-to-end test matrix:
  - `make test-fs-grow` — bare FAT32 grow, info-output assertions, fsck
  - `make test-wholedisk-grow` — synthesizes a 256 MiB MBR+FAT32+free
    image, writes ~20 MiB of test data, runs combined grow, verifies
    SHA-256 checksums of all files survive
  - `make test-safety` — 4 refusal scenarios
- GitHub Actions CI on macos-13 (x86_64) and macos-14 (arm64), strict
  `-Werror` build, full `make test`.
- Universal arm64+x86_64 release binary via `make universal`.

### Known Limitations / Roadmap

This 1.0 release intentionally ships a tightly-scoped feature set. The
following are NOT implemented and will return clear refusal errors:

- **FAT16 grow** — read/inspect works, grow refuses. Planned for 1.1.
- **FAT12 grow** — read/inspect works, grow refuses. Niche; may not ship.
- **Filesystem shrink** — refuses entirely. Requires walking the FAT to
  find the last allocated cluster and refusing if data extends past the
  shrink target. Planned for 1.2.
- **GPT slot edit** — read-only detection only (probes the "EFI PART"
  signature); whole-disk grow only handles MBR. Planned for 1.3.
- **Cluster-size change** — the grow keeps `BPB_SecPerClus` constant.
  Cluster numbers therefore stay valid without rewriting any directory
  entries. Changing cluster size during grow would require libparted-
  style cluster remapping (~10× the code). Not planned.
- **Code signing / notarization** — the released binary is unsigned. macOS
  Gatekeeper will quarantine it on download. See README "Quarantine
  removal" section.

### Bug Fixes During Development

The following macOS-specific issues were discovered and fixed before 1.0:

- Raw character device `/dev/rdiskN` requires sector-aligned I/O lengths.
  FAT[1] cleanliness check originally read 8 bytes (`uint8_t buf[8]`),
  which returned EINVAL on raw devices. Now reads a full sector.
- `F_FULLFSYNC` returns ENOTTY on character special devices. fg_sync now
  treats this as a no-op (raw character device writes are already
  synchronous to the driver).
- `O_EXLOCK` open returns EBUSY (not EAGAIN) when diskarbitrationd is
  mid-arbitration. Fallback now handles both errnos.
- Static-buffer aliasing in `fg_format_bytes` made `printf("%s/%s", a, b)`
  show `b` for both slots. Fixed via 4-slot round-robin buffer.

[1.0.0]: https://github.com/pacnpal/fatgrow/releases/tag/v1.0.0
