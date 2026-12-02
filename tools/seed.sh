#!/bin/sh
set -eu
disk=$1
mode=${2:-fresh}
files=/usr/share/solin
disktool mkdir "$disk" /bin

if [ "$mode" = existing-userland ]; then
    # Refresh the previous release's stock tools. Preserve locally replaced
    # programs, source edits, and commands the user explicitly removed.
    old=$(mktemp)
    trap 'rm -f "$old"' EXIT
    while read -r hash path input operation; do
        if disktool extract "$disk" "$path" > "$old"; then
            actual=$(sha256sum "$old")
            if [ "${actual%% *}" = "$hash" ]; then
                disktool "$operation" "$disk" "$path" "$files/$input"
            fi
        else
            status=$?
            [ "$status" = 3 ] || exit "$status"
        fi
    done <<'STOCK'
850a894a105849c02ace2a8524d7bddedfe53cf567d85e8b8d5b6ca3b47d50d4 /bin/cat cat.elf install
a2829e54c05b94189f047b8f039a32c1c311a849f63c7a758043f40780665060 /bin/ls ls.elf install
8fdf3fcfbb43468751214e499e4edc543f3324cebd45fca41e74499548c118f9 /bin/cc cc.elf install
659ded86d95401fc10b818cc4d834973933fbeeea69874663023f229ceff97de /bin/ccvm ccvm.elf install
506989b710d0b3fdcd596f7225454de9442d8e66889e9bdeb36c0e5c802ad95d /cc.c cc.c replace-source
STOCK
else
    if [ "$mode" = fresh ]; then
        disktool seed "$disk" /hello "$files/hello.elf"
    fi
    for name in cat ls spin ed cc ccvm; do
        disktool seed "$disk" "/bin/$name" "$files/$name.elf"
    done
    disktool source "$disk" /cc.c "$files/cc.c"
fi
for name in init sh; do
    disktool seed-boot "$disk" "/bin/$name" "$files/$name.elf"
done
for name in grep wc; do
    disktool seed "$disk" "/bin/$name" "$files/$name.elf"
done
for name in echo mkdir rm touch write ps uname free uptime poweroff reboot; do
    disktool seed "$disk" "/bin/$name" "$files/core.elf"
done
disktool mark-release "$disk"
