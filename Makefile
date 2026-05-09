CC      ?= clang
WARN    := -Wall -Wextra -Wpedantic -Wshadow \
           -Wstrict-prototypes -Wmissing-prototypes
CFLAGS  ?= -O2 -g -std=c11 $(WARN) -D_DARWIN_C_SOURCE
LDFLAGS ?=
LDLIBS  ?=

# Set ARCH to override the build architecture(s):
#   make                              # native build (whatever uname -m says)
#   make ARCH="-arch arm64"           # arm64-only
#   make universal                    # arm64 + x86_64 fat binary
ARCH    ?=

SRC := src/main.c src/device.c src/mbr.c src/gpt.c src/fat.c \
       src/grow.c src/wholedisk.c src/checkpoint.c src/util.c
OBJ := $(SRC:.c=.o)
HDR := $(wildcard src/*.h)

BIN := fatgrow

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(ARCH) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

src/%.o: src/%.c $(HDR)
	$(CC) $(ARCH) $(CFLAGS) -c -o $@ $<

# Universal arm64+x86_64 binary for the release artifact.
universal:
	$(MAKE) clean
	$(MAKE) ARCH="-arch arm64 -arch x86_64" CFLAGS="-O2 -std=c11 $(WARN) -D_DARWIN_C_SOURCE"
	@lipo -info $(BIN)
	@strip -x $(BIN)
	@ls -lh $(BIN)

clean:
	rm -f $(BIN) src/*.o
	rm -rf dist/

# Pack the universal binary + license + readme + checksum into a tarball
# suitable for attaching to a GitHub release.
VERSION ?= 1.0.0
RELEASE_NAME := fatgrow-$(VERSION)-macos-universal
dist: universal
	mkdir -p dist/$(RELEASE_NAME)
	cp $(BIN) README.md LICENSE COPYING NOTICE CHANGELOG.md dist/$(RELEASE_NAME)/
	cd dist && tar -czf $(RELEASE_NAME).tar.gz $(RELEASE_NAME) && \
	  shasum -a 256 $(RELEASE_NAME).tar.gz > $(RELEASE_NAME).tar.gz.sha256
	@ls -lh dist/

# Build a 64MB FAT32 test image and a 16MB FAT16 image using newfs_msdos
# (ships with macOS) via hdiutil attach -nomount.
test-images: tests/fat32.img tests/fat16.img

tests/fat32.img:
	mkdir -p tests
	dd if=/dev/zero of=$@ bs=1m count=64 2>/dev/null
	@DEV=$$(hdiutil attach -nomount $@ | awk '{print $$1; exit}') && \
	 /sbin/newfs_msdos -F 32 -v FAT32TEST "$$DEV" >/dev/null 2>&1 ; rc=$$? ; \
	 hdiutil detach "$$DEV" >/dev/null 2>&1; exit $$rc

tests/fat16.img:
	mkdir -p tests
	dd if=/dev/zero of=$@ bs=1m count=16 2>/dev/null
	@DEV=$$(hdiutil attach -nomount $@ | awk '{print $$1; exit}') && \
	 /sbin/newfs_msdos -F 16 -v FAT16TEST "$$DEV" >/dev/null 2>&1 ; rc=$$? ; \
	 hdiutil detach "$$DEV" >/dev/null 2>&1; exit $$rc

# Smoke test: print info on the test images.
smoke: $(BIN) test-images
	./$(BIN) --info tests/fat32.img
	./$(BIN) --info tests/fat16.img

# ---- CI-runnable tests ---------------------------------------------------
# These tests exercise the binary end-to-end on synthetic images. The
# fatgrow operations themselves never use sudo; only test-data setup
# touches macOS device tooling (hdiutil, diskutil, newfs_msdos), which
# is allowed against virtual disks attached from regular files.

# Phase 2: bare-FAT grow. Take the 64 MiB tests/fat32.img, extend the
# file to 256 MiB, then grow the FS to fill it.
test-fs-grow: $(BIN) tests/fat32.img
	@rm -f tests/grow.img
	cp tests/fat32.img tests/grow.img
	python3 -c "import os; os.truncate('tests/grow.img', 256*1024*1024)"
	./$(BIN) --info tests/grow.img
	./$(BIN) --grow --size max --dry-run tests/grow.img
	./$(BIN) --grow --size max --i-have-a-backup --no-progress tests/grow.img
	./$(BIN) --info tests/grow.img | grep -q "Total sectors : 524288"
	./$(BIN) --info tests/grow.img | grep -q "Clusters      : 516128"
	./$(BIN) --info tests/grow.img | grep -q "Filesystem    : FAT32"
	@DEV=$$(hdiutil attach -nomount tests/grow.img | awk '{print $$1; exit}') && \
	 /sbin/fsck_msdos -n "$$DEV"; rc=$$? ; \
	 hdiutil detach "$$DEV" >/dev/null 2>&1; \
	 if [ $$rc -ne 0 ]; then echo "fsck_msdos FAIL"; exit 1; fi
	@echo "PASS: test-fs-grow"

# Phase 3: combined MBR slot + FS grow. Build a 256 MiB image with one
# 64 MiB FAT32 slot followed by trailing free space, write test files,
# grow it, then verify checksums survive.
test-wholedisk-grow: $(BIN)
	mkdir -p tests
	@rm -f tests/wholedisk.img tests/wd-before.txt tests/wd-after.txt
	dd if=/dev/zero of=tests/wholedisk.img bs=1m count=256 2>/dev/null
	@DEV=$$(hdiutil attach -nomount tests/wholedisk.img | awk '{print $$1; exit}') && \
	 diskutil partitionDisk "$$DEV" 2 MBR FAT32 WD_TEST 64M "Free Space" GAP R \
	   >/dev/null && \
	 MNT=/Volumes/WD_TEST && \
	 dd if=/dev/urandom of="$$MNT/data1.bin" bs=1m count=5 2>/dev/null && \
	 dd if=/dev/urandom of="$$MNT/data2.bin" bs=1m count=15 2>/dev/null && \
	 echo hello > "$$MNT/text.txt" && \
	 mkdir "$$MNT/sub" && echo nested > "$$MNT/sub/nested.txt" && \
	 shasum -a 256 "$$MNT/data1.bin" "$$MNT/data2.bin" \
	    "$$MNT/text.txt" "$$MNT/sub/nested.txt" \
	    | sed "s|$$MNT/||g" > tests/wd-before.txt && \
	 diskutil unmount "$${DEV}s1" >/dev/null && \
	 hdiutil detach "$$DEV" >/dev/null
	./$(BIN) --grow --size max --dry-run tests/wholedisk.img
	./$(BIN) --grow --size max --i-have-a-backup --no-progress tests/wholedisk.img
	@DEV=$$(hdiutil attach -nomount tests/wholedisk.img | awk '{print $$1; exit}') && \
	 diskutil mount "$${DEV}s1" >/dev/null && \
	 MNT=/Volumes/WD_TEST && \
	 shasum -a 256 "$$MNT/data1.bin" "$$MNT/data2.bin" \
	    "$$MNT/text.txt" "$$MNT/sub/nested.txt" \
	    | sed "s|$$MNT/||g" > tests/wd-after.txt && \
	 SLOT_SECS=$$(diskutil info "$${DEV}s1" | awk '/Total Size/ {gsub(/[(),]/,""); for(i=1;i<=NF;i++) if($$i ~ /^[0-9]+$$/) {print $$i; exit}}') && \
	 echo "post-grow slot bytes: $$SLOT_SECS" && \
	 diskutil unmount "$${DEV}s1" >/dev/null && \
	 /sbin/fsck_msdos -n "$${DEV}s1"; rc=$$? ; \
	 hdiutil detach "$$DEV" >/dev/null 2>&1; \
	 if [ $$rc -ne 0 ]; then echo "fsck_msdos FAIL"; exit 1; fi
	@diff -q tests/wd-before.txt tests/wd-after.txt \
	   && echo "PASS: test-wholedisk-grow (checksums match, fsck clean)" \
	   || (echo "FAIL: checksums diverged"; exit 1)

# Safety-gate tests: ensure refusals fire correctly.
test-safety: $(BIN) tests/fat32.img
	@rm -f tests/safety.img
	cp tests/fat32.img tests/safety.img
	python3 -c "import os; os.truncate('tests/safety.img', 128*1024*1024)"
	@echo "Test 1: refuse without --i-have-a-backup"
	@! ./$(BIN) --grow --size max tests/safety.img >/dev/null 2>&1 || (echo FAIL; exit 1)
	@echo "Test 2: refuse target same/smaller than current"
	@! ./$(BIN) --grow --size 64M --i-have-a-backup tests/safety.img >/dev/null 2>&1 || (echo FAIL; exit 1)
	@echo "Test 3: refuse target > device"
	@! ./$(BIN) --grow --size 1G --i-have-a-backup tests/safety.img >/dev/null 2>&1 || (echo FAIL; exit 1)
	@echo "Test 4: refuse --resume without checkpoint"
	@! ./$(BIN) --grow --size max --i-have-a-backup --resume tests/safety.img >/dev/null 2>&1 || (echo FAIL; exit 1)
	@echo "PASS: test-safety"

# Aggregate.
test: smoke test-fs-grow test-wholedisk-grow test-safety
	@echo ""
	@echo "ALL TESTS PASSED"

# Back-compat aliases.
grow-test: test-fs-grow
wholedisk-grow-test: test-wholedisk-grow

.PHONY: all clean universal dist test-images smoke test test-fs-grow \
        test-wholedisk-grow test-safety grow-test wholedisk-grow-test
