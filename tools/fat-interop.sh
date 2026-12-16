#!/bin/sh
# tools/fat-interop.sh - Check lib/fat.c against mtools, an independent FAT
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

echo "fat-interop: mtools and AUREON read each other's FAT32 images"
