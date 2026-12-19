#!/bin/sh
# tests/unit/make_ext2_images.sh OUT_DIR - the ext2 images test_ext2 reads:
# ext2-1k.img (1 KiB blocks) and ext2-4k.img (4 KiB blocks), made by
# mke2fs from the same small tree.
set -eu
out=$1
tree=$(mktemp -d)
trap 'rm -rf "$tree"' EXIT
printf 'hello ext2\n' > "$tree/hello.txt"
mkdir -p "$tree/docs/deep"
printf 'nested\n' > "$tree/docs/deep/note.txt"
# 300000 bytes: past the direct and single indirect blocks at 1 KiB.
python3 -c 'import sys; sys.stdout.buffer.write(bytes((i * 7 + i // 251) & 0xff for i in range(300000)))' \
    > "$tree/big.bin"
# A hole in the middle: 4096 bytes, 92000 of nothing, then "end".
printf 'start' > "$tree/sparse.bin"
dd if=/dev/zero of="$tree/sparse.bin" bs=1 count=0 seek=100000 2>/dev/null
printf 'end' >> "$tree/sparse.bin"
mkdir -p "$out"
mke2fs -q -F -t ext2 -b 1024 -L AUREON-EXT2 -d "$tree" "$out/ext2-1k.img" 2048 >/dev/null
mke2fs -q -F -t ext2 -b 4096 -L AUREON-EXT2 -d "$tree" "$out/ext2-4k.img" 2048 >/dev/null
