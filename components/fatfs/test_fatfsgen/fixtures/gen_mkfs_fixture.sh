#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
#
# Regenerates mkfs_fat12.img, a FAT image created by mkfs.fat and the Linux vfat driver (not by fatfsgen.py),
# used by test_fatfsparse.py to check that fatfsparse.py handles images from foreign tools.
#
# Usage (host with Docker, e.g. OrbStack on macOS):
#   ./gen_mkfs_fixture.sh
# Usage (as root on Linux with dosfstools and mtools installed, needs loop mount support):
#   ./gen_mkfs_fixture.sh --inside
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMAGE_NAME="mkfs_fat12.img"
DOCKER_IMAGE="debian:bookworm-slim"

if [[ "${1:-}" != "--inside" ]]; then
    # --privileged is needed for the loop mount
    exec docker run --rm --privileged \
        -v "${SCRIPT_DIR}:/fixtures" \
        -w /fixtures \
        "${DOCKER_IMAGE}" \
        bash -c "apt-get update -qq && apt-get install -y -qq dosfstools mtools >/dev/null && ./gen_mkfs_fixture.sh --inside && chown $(id -u):$(id -g) ${IMAGE_NAME}"
fi

OUT="${SCRIPT_DIR}/${IMAGE_NAME}"
WORK="$(mktemp -d)"
# Unmount first, otherwise rm -rf would delete the files inside the mounted image
trap 'if mountpoint -q "${WORK}/mnt"; then umount "${WORK}/mnt"; fi; rm -rf "${WORK}"' EXIT

# 128 KiB, 512 B sectors, 1 sector per cluster, FAT12, no volume label (fatfsparse extracts into "NO NAME")
rm -f "${OUT}"
mkfs.fat -C -F 12 -S 512 -s 1 -i 12345678 "${OUT}" 128 >/dev/null

# Files are written through the Linux vfat driver (loop mount), because it fills
# DIR_CrtTimeTenth with a non-zero value; mtools and fatfsgen.py always write 0.
MNT="${WORK}/mnt"
mkdir -p "${MNT}"
mount -o loop,shortname=mixed "${OUT}" "${MNT}"

printf 'Hello, World!\n' > "${MNT}/hello.txt"
sleep 0.3  # different sub-second creation times for the entries
printf 'long file name content\n' > "${MNT}/this_is_a_long_name.txt"
sleep 0.3
mkdir "${MNT}/subdir"
printf 'nested file content\n' > "${MNT}/subdir/nested.txt"
sleep 0.3
printf 'to be deleted\n' > "${MNT}/deleted.txt"
rm "${MNT}/deleted.txt"

umount "${MNT}"

# Attribute bits other than ARCHIVE/DIRECTORY alone (read-only file, hidden + system directory)
mattrib -i "${OUT}" +r ::/hello.txt
mattrib -i "${OUT}" +h +s ::/subdir

mdir -i "${OUT}" -/ ::/
