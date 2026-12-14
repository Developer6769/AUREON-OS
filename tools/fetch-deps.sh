#!/usr/bin/env bash
#
# fetch-deps.sh - Download pinned third-party build dependencies.
#
# AUREON OS does not vendor third-party code. Instead this script fetches exact,
# pinned revisions so that every build (local or CI) uses identical inputs.
#
# Dependencies:
#   limine           Prebuilt Limine bootloader binaries (BOOTX64.EFI,
#                    limine-uefi-cd.bin). Used only to assemble the boot image.
#   limine-protocol  limine.h, the C header describing the Limine boot protocol
#                    request/response structures. Compiled into the kernel.
#
# Licenses: limine is BSD-2-Clause, limine-protocol is 0BSD (see their LICENSE files).
#
# Usage: tools/fetch-deps.sh [destination-dir]   (default: third_party)

set -euo pipefail

# Pinned versions. Bump deliberately, never implicitly.
readonly LIMINE_URL="https://github.com/limine-bootloader/limine.git"
readonly LIMINE_TAG="v11.2.1-binary"
readonly LIMINE_PROTOCOL_URL="https://github.com/limine-bootloader/limine-protocol.git"
readonly LIMINE_PROTOCOL_COMMIT="877c2d4c50e170575f8b8e7fbf7b8fa89b1dc157"

readonly DEST="${1:-third_party}"

log() { printf '[fetch-deps] %s\n' "$*"; }
die() { printf '[fetch-deps] error: %s\n' "$*" >&2; exit 1; }

command -v git >/dev/null 2>&1 || die "git is required"

mkdir -p "$DEST"

fetch_limine() {
    local dir="$DEST/limine"
    if [[ -f "$dir/BOOTX64.EFI" ]]; then
        log "limine $LIMINE_TAG already present"
        return
    fi
    rm -rf "$dir"
    log "cloning limine $LIMINE_TAG"
    git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$LIMINE_TAG" "$LIMINE_URL" "$dir"
    [[ -f "$dir/BOOTX64.EFI" ]] || die "limine checkout is missing BOOTX64.EFI"
    [[ -f "$dir/limine-uefi-cd.bin" ]] || die "limine checkout is missing limine-uefi-cd.bin"
}

fetch_limine_protocol() {
    local dir="$DEST/limine-protocol"
    if [[ -d "$dir/.git" ]] &&
        [[ "$(git -C "$dir" rev-parse HEAD)" == "$LIMINE_PROTOCOL_COMMIT" ]]; then
        log "limine-protocol ${LIMINE_PROTOCOL_COMMIT:0:12} already present"
        return
    fi
    rm -rf "$dir"
    log "fetching limine-protocol ${LIMINE_PROTOCOL_COMMIT:0:12}"
    git init --quiet "$dir"
    git -C "$dir" remote add origin "$LIMINE_PROTOCOL_URL"
    git -C "$dir" fetch --quiet --depth 1 origin "$LIMINE_PROTOCOL_COMMIT"
    git -C "$dir" -c advice.detachedHead=false checkout --quiet FETCH_HEAD
    [[ -f "$dir/include/limine.h" ]] || die "limine-protocol checkout is missing include/limine.h"
}

fetch_limine
fetch_limine_protocol
log "done"
