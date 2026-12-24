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
# For the changes: a second name, links, and a directory of many blocks.
ln "$tree/docs/deep/note.txt" "$tree/docs/hard.txt"
ln -s deep/note.txt "$tree/docs/short-link"
ln -s "$(printf '%0100d' 0)" "$tree/docs/long-link"
mkdir "$tree/docs/many"
for i in $(seq 300); do : > "$tree/docs/many/a-file-with-a-long-name-$i"; done
printf '%0700d' 7 > "$tree/value"
mv "$tree/value" "$tree.value"
trap 'rm -rf "$tree" "$tree.value"' EXIT
mkdir -p "$out"
for size in 1 4; do
    image=$out/ext2-${size}k.img
    mke2fs -q -F -t ext2 -b $((size * 1024)) -N 1024 -L AUREON-EXT2 -d "$tree" "$image.tmp" \
        $((size == 1 ? 4096 : 2048)) >/dev/null
    # An extended attribute too large for the inode, and an htree for the
    # large directory (e2fsck ends with 1 when it changed something).
    debugfs -w -R "ea_set -f $tree.value /docs/hard.txt user.big" "$image.tmp" 2>/dev/null
    e2fsck -fyD "$image.tmp" >/dev/null 2>&1 || [ $? -eq 1 ]
    mv "$image.tmp" "$image"
done
