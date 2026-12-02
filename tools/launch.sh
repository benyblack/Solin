#!/bin/sh
set -eu

disk=/data/solin.img
sample=/usr/share/solin/hello.elf

# The entry point holds the volume lock across disk edits and QEMU execution.
# Stage offline edits beside the image so a failed install leaves it intact.
edit_disk() (
    # Earlier releases only held QEMU's byte-range locks on the raw image.
    exec 9<>"$disk"
    flock --fcntl --nonblock 9 || { echo "Disk is in use." >&2; exit 1; }
    pending=$(mktemp /data/.solin-img.XXXXXX) || exit 1
    trap 'rm -f "$pending"' EXIT
    cp "$disk" "$pending" && disktool "$1" "$pending" "$2" "$3" &&
        sync -f "$pending" && mv "$pending" "$disk" && sync -f /data
)

if [ "${1:-}" = install ]; then
    edit_disk install "${2:?missing program name}" "${3:-$sample}"
    exit
fi
if [ "$(stat -c %s "$disk")" = 8192 ]; then
    if ! edit_disk upgrade hello "$sample"; then
        echo "Could not upgrade the disk. Starting Solin with the original image." >&2
    fi
fi
exec qemu-system-aarch64 -machine virt,gic-version=2 -cpu cortex-a53 -smp 1 -m "$(cat /usr/share/solin/ram-mib)M" \
    -nodefaults -display none -serial stdio -monitor none -nic none \
    -global virtio-mmio.force-legacy=false \
    -drive "if=none,id=storage,file=$disk,format=raw,cache=writethrough" \
    -device virtio-blk-device,drive=storage -kernel /solin.elf "$@"
