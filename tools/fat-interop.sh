#!/bin/sh
# tools/fat-interop.sh - Check lib/fs/fat.c against mtools, an independent FAT
# implementation, both ways:
#   1. An image made by AUREON's FAT code (tests/unit/test_fat.c) is listed
#      and read with mtools: long names, directories, file contents.
#   2. An image formatted and filled by mtools is read by AUREON's code,
#      which writes a file back that mtools then reads.
# Run from the repository root after `make unit-test` (make test-fat does).
set -eu

TEST=build/unit/test_fat
DIR=build/fat-interop
export MTOOLS_SKIP_CHECK=1

rm -rf "$DIR"
mkdir -p "$DIR"
fail() { echo "fat-interop: FAIL: $*"; exit 1; }

# 1. Ours, read by mtools.
FAT_IMAGE="$DIR/ours.img" "$TEST" > /dev/null
mdir -i "$DIR/ours.img" -/ -a :: > "$DIR/ours.txt" || fail "mdir cannot list our image"
for name in "A long file name, with spaces.text" "Long Name Two.txt" "top.txt" \
            "file number 39.txt" "big.bin"; do
    grep -qF "$name" "$DIR/ours.txt" || fail "mdir does not show \"$name\""
done
[ "$(mtype -i "$DIR/ours.img" ::/HELLO.TXT)" = "Hello" ] || fail "HELLO.TXT reads wrong"
[ "$(mtype -i "$DIR/ours.img" ::/docs/notes/big.bin)" = "tiny" ] || fail "big.bin reads wrong"
[ "$(mtype -i "$DIR/ours.img" "::/A long file name, with spaces.text")" = "long" ] ||
    fail "the long-named file reads wrong"
mcopy -n -i "$DIR/ours.img" ::/docs/log "$DIR/log" || fail "mcopy cannot read docs/log"
[ "$(wc -c < "$DIR/log")" -eq 3700 ] || fail "docs/log has the wrong size"

# 2. Theirs, read and written by ours.
truncate -s 64M "$DIR/theirs.img"
mformat -i "$DIR/theirs.img" -F -v THEIRS :: || fail "mformat failed"
mmd -i "$DIR/theirs.img" "::/From mtools"
printf 'Written by mtools.\n' > "$DIR/in.txt"
mcopy -i "$DIR/theirs.img" "$DIR/in.txt" "::/From mtools/Long Name Made Elsewhere.txt"
FAT_INPUT="$DIR/theirs.img" "$TEST" || fail "AUREON's FAT code failed on the mtools image"
[ "$(mtype -i "$DIR/theirs.img" "::/From mtools/reply.txt")" = "AUREON was here" ] ||
    fail "mtools does not read the file AUREON wrote"

# 3. FAT12 (a 1.44 MB floppy) and FAT16 (32 MiB) made by mtools, read and
# written by ours.
for kind in floppy:1440K:12 small:32M:16; do
    name=${kind%%:*}
    rest=${kind#*:}
    size=${rest%%:*}
    bits=${rest#*:}
    image="$DIR/$name.img"
    truncate -s "$size" "$image"
    if [ "$bits" = 12 ]; then
        mformat -i "$image" -f 1440 -v FLOPPY :: || fail "mformat (FAT12) failed"
    else
        mformat -i "$image" -v SMALL :: || fail "mformat (FAT16) failed"
    fi
    minfo -i "$image" :: | grep -q "FAT$bits" || fail "mtools did not make FAT$bits"
    mmd -i "$image" "::/From mtools"
    mcopy -i "$image" "$DIR/in.txt" "::/From mtools/Long Name Made Elsewhere.txt"
    FAT_INPUT="$image" "$TEST" || fail "AUREON's FAT code failed on the mtools FAT$bits image"
    [ "$(mtype -i "$image" "::/From mtools/reply.txt")" = "AUREON was here" ] ||
        fail "mtools does not read the file AUREON wrote on FAT$bits"
done

# 4. The host tools: an image made by mkfs-aureon, filled by mtools, then
# every image here checked by fsck-aureon (clean, as all should be).
truncate -s 40M "$DIR/mkfs.img"
build/tools/mkfs-aureon "$DIR/mkfs.img" TOOLS > /dev/null || fail "mkfs-aureon failed"
minfo -i "$DIR/mkfs.img" :: | grep -q "TOOLS" || fail "mtools does not see mkfs-aureon's label"
mmd -i "$DIR/mkfs.img" "::/made by mtools"
mcopy -i "$DIR/mkfs.img" "$DIR/in.txt" "::/made by mtools/note.txt"
for image in ours theirs floppy small mkfs; do
    build/tools/fsck-aureon "$DIR/$image.img" > "$DIR/fsck-$image.txt" ||
        fail "fsck-aureon finds problems in $image.img: $(cat "$DIR/fsck-$image.txt")"
done
# A lost cluster, made by hand in the FAT of mkfs.img: found, then fixed.
python3 - "$DIR/mkfs.img" <<'PY'
import struct, sys
with open(sys.argv[1], "r+b") as f:
    boot = f.read(512)
    reserved, fats = struct.unpack_from("<HB", boot, 14)
    fat_sectors = struct.unpack_from("<I", boot, 36)[0]
    for copy in range(fats):
        f.seek((reserved + copy * fat_sectors) * 512 + 1000 * 4)
        f.write(struct.pack("<I", 0x0FFFFFFF))
PY
if build/tools/fsck-aureon "$DIR/mkfs.img" > "$DIR/fsck-lost.txt"; then
    fail "fsck-aureon misses a lost cluster"
fi
grep -q "1 lost clusters" "$DIR/fsck-lost.txt" || fail "fsck-aureon reports: $(cat "$DIR/fsck-lost.txt")"
build/tools/fsck-aureon -f "$DIR/mkfs.img" > /dev/null || true
build/tools/fsck-aureon "$DIR/mkfs.img" > /dev/null || fail "fsck-aureon -f did not fix the lost cluster"

echo "fat-interop: mtools and AUREON read each other's FAT12, FAT16 and FAT32 images;"
echo "fat-interop: mkfs-aureon and fsck-aureon agree with mtools"
