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
    bytes=$(stat -c %s "$disk")
    case $bytes in
        8192|532480)
            seed_mode=fresh
            if [ "$bytes" = 532480 ]; then seed_mode=existing-program-disk; fi
            disktool create "$pending" "$disk" && solin-seed "$pending" "$seed_mode" || exit 1
            ;;
        *)
            cp --sparse=always "$disk" "$pending" || exit 1
            release=$(disktool release "$pending") || exit 1
            if [ "$release" = 0 ]; then solin-seed "$pending" existing-userland || exit 1; fi
            ;;
    esac
    if [ "$1" = install ]; then
        disktool install "$pending" "$2" "$3" || exit 1
    fi
    sync -f "$pending" && mv "$pending" "$disk" && sync -f /data
)

if [ "${1:-}" = install ]; then
    edit_disk install "${2:?missing program name}" "${3:-$sample}"
    exit
fi
case $(stat -c %s "$disk") in
    8192|532480) edit_disk upgrade ;;
    *)
        release=$(disktool release "$disk")
        if [ "$release" = 0 ]; then edit_disk upgrade; fi
        ;;
esac
exec qemu-system-aarch64 -machine virt,gic-version=2 -cpu cortex-a53 -smp 1 -m "$(cat /usr/share/solin/ram-mib)M" \
    -nodefaults -display none -serial stdio -monitor none -nic none \
    -global virtio-mmio.force-legacy=false \
    -drive "if=none,id=storage,file=$disk,format=raw,cache=writethrough" \
    -device virtio-blk-device,drive=storage -kernel /solin.elf "$@"
