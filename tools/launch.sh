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
        8192|532480|67141632)
            disktool create "$pending" "$disk" || exit 1
            ;;
        *)
            cp --sparse=always "$disk" "$pending" || exit 1
            ;;
    esac
    release=$(disktool release "$pending") || exit 1
    case "$bytes:$release" in
        8192:*) solin-seed "$pending" fresh || exit 1 ;;
        532480:*) solin-seed "$pending" existing-program-disk || exit 1 ;;
        *:0) solin-seed "$pending" existing-userland || exit 1 ;;
        *:1) solin-seed "$pending" existing-shell || exit 1 ;;
        *:2) solin-seed "$pending" existing-native || exit 1 ;;
        *:3) ;;
        *) echo "Unsupported system release $release." >&2; exit 1 ;;
    esac
    if [ "$(stat -c %s "$pending")" = 134217728 ]; then
        disktool boot-seed "$pending" /solin.elf || exit 1
    fi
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
    8192|532480|67141632) edit_disk upgrade ;;
    *)
        release=$(disktool release "$disk")
        if [ "$release" != 3 ]; then edit_disk upgrade; fi
        ;;
esac
exec qemu-system-aarch64 -machine virt,gic-version=2,highmem-ecam=off -device i6300esb,addr=1 -action watchdog=reset -cpu cortex-a53 -smp 1 -m "$(cat /usr/share/solin/ram-mib)M" \
    -nodefaults -display none -serial stdio -monitor none -nic none \
    -global virtio-mmio.force-legacy=false \
    -drive "if=none,id=storage,file=$disk,format=raw,cache=writethrough" \
    -device virtio-blk-device,drive=storage -kernel /boot.elf "$@"
