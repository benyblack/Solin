#!/bin/sh
set -eu
disk=$1
mode=${2:-fresh}
files=/usr/share/solin
# User-edited registrations survive upgrades and repeated installs.
register_app() {
    for directory in /etc /etc/solin /etc/solin/apps; do
        if disktool extract "$disk" "$directory" >/dev/null; then
            echo "Preserved existing $directory file; skipping application registration." >&2
            return 0
        else
            [ "$?" = 3 ] || return 1
        fi
        disktool mkdir "$disk" "$directory"
    done
    disktool source "$disk" "/etc/solin/apps/$1.app" "$files/app-entries/$1.app"
}
if [ "$mode" = register-app ]; then
    register_app "${3:?missing app id}"
    exit
fi
# Refresh stock inputs by content, leaving edited files and deletions alone.
upgrade_stock() (
    old=$(mktemp)
    trap 'rm -f "$old" "$old.normalized"' EXIT
    set --
    version=${mode#stock-v}
    while [ "$version" -ge 3 ]; do
        set -- "$@" "$files/stock-v$version.sha256"
        version=$((version - 1))
    done
    stock=$(cat "$@")
    update_stock() {
        path=$1 input=$2 op=$3
        hash=$(printf '%s\n' "$stock" | awk -v path="$input" '$2 == path {print $1; exit}')
        if [ -z "$hash" ]; then
            if [ "$op" = install ]; then op=seed; else op=source; fi
            disktool "$op" "$disk" "$path" "$files/$input"
            return
        fi
        new=$(sha256sum "$files/$input")
        [ "${new%% *}" != "$hash" ] || return 0
        if disktool extract "$disk" "$path" > "$old"; then
            actual=$(sha256sum "$old")
            if ! printf '%s\n' "$stock" | awk -v path="$input" -v hash="${actual%% *}" '
                $2 == path && $1 == hash { found = 1; exit }
                END { exit !found }
            '; then
                # Factory GCC builds can differ only in a temporary object filename
                # in the ELF symbol table. The optional third column recognizes them.
                canonical=$(printf '%s\n' "$stock" | awk -v path="$input" '$2 == path && NF >= 3 {print $3; exit}')
                [ -n "$canonical" ] || return 0
                LC_ALL=C sed -zE 's/^cc[[:alnum:]]{6}\.o$/ccXXXXXX.o/' "$old" > "$old.normalized"
                actual=$(sha256sum "$old.normalized")
                printf '%s\n' "$stock" | awk -v path="$input" -v hash="${actual%% *}" '
                    $2 == path && $3 == hash { found = 1; exit }
                    END { exit !found }
                ' || return 0
            fi
            disktool "$op" "$disk" "$path" "$files/$input"
        else
            [ "$?" = 3 ] || return 1
        fi
    }
    for name in as kcc cc ld elfld build-kernel build-userland init sh ls spin ed grep wc cat; do
        update_stock "/bin/$name" "$name.elf" install
    done
    for name in echo mkdir rm touch write ps uname free uptime poweroff reboot fsck mv kernel-install release-install; do
        update_stock "/bin/$name" core.elf install
    done
    for name in desktop editor terminal xserver movie triangle checker breakout netstat ether ifconfig ping udp-echo udp-send tcp-echo tcp-send httpd greet-web fetch netup dhcp lookup pkg pkg-sign svc svcd health; do
        update_stock "/bin/$name" "$name.elf" install
    done
    if [ "${mode#stock-v}" -ge 46 ] &&
       disktool extract "$disk" /etc/mpv/mpv.conf >/dev/null 2>&1; then
        update_stock /etc/mpv/mpv.conf mpv.conf install-file
    fi
    for src in "$files"/cc_*.h "$files/cc.c" "$files/ld.c"; do
        update_stock "/${src##*/}" "${src##*/}" replace-source
    done
    for directory in kernel boot include user user/guest; do
        disktool mkdir "$disk" "/$directory"
        for src in "$files/$directory"/*; do
            [ -f "$src" ] || continue
            update_stock "/$directory/${src##*/}" "$directory/${src##*/}" replace-source
        done
    done
)

seed_optional_tools() {
    for name in desktop editor terminal xserver movie triangle checker breakout netstat ether ifconfig ping udp-echo udp-send tcp-echo tcp-send httpd greet-web fetch netup dhcp lookup pkg pkg-sign svc svcd health; do
        disktool seed "$disk" "/bin/$name" "$files/$name.elf"
    done
}

seed_development_tools() {
    seed_optional_tools
    disktool seed "$disk" /bin/build-userland "$files/build-userland.elf"
    disktool seed "$disk" /bin/release-install "$files/core.elf"
    disktool mkdir "$disk" /user
    disktool mkdir "$disk" /user/guest
    for src in "$files"/user/*; do
        if [ -f "$src" ]; then disktool source "$disk" "/user/${src##*/}" "$src"; fi
    done
    for src in "$files"/user/guest/*; do
        disktool source "$disk" "/user/guest/${src##*/}" "$src"
    done
}

disktool mkdir "$disk" /bin
# Earlier releases allowed an ordinary file here. Preserve it on upgrade.
if disktool extract "$disk" /etc >/dev/null; then
    echo "Preserved existing /etc file; saved network configuration needs an /etc directory." >&2
else
    [ "$?" = 3 ] || exit 1
    disktool mkdir "$disk" /etc
    register_app files
    register_app terminal
    register_app movie
    register_app triangle
    register_app checker
    register_app breakout
    for app in xeyes xmessage xterm xedit galculator mpv; do
        if disktool extract "$disk" "/bin/$app" >/dev/null; then
            register_app "$app"
        else
            [ "$?" = 3 ] || exit 1
        fi
    done
fi
# Preserve a pre-existing file at /movies on older disks.
if disktool extract "$disk" /movies >/dev/null; then
    echo "Preserved existing /movies file; demo movie is available on fresh disks." >&2
else
    [ "$?" = 3 ] || exit 1
    disktool mkdir "$disk" /movies
    disktool source "$disk" /movies/demo.mpg "$files/demo.mpg"
fi
case "$mode" in
stock-v[3-9]|stock-v[1-4][0-9]|stock-v50|stock-v51|stock-v52|stock-v53|stock-v54)
    upgrade_stock
    # Release 3 had core.elf but did not yet expose its release-install alias.
    if [ "$mode" = stock-v3 ]; then
        disktool seed "$disk" /bin/release-install "$files/core.elf"
    fi
    disktool mark-release "$disk"
    exit ;;
esac

if [ "$mode" = existing-userland ] || [ "$mode" = existing-shell ] || [ "$mode" = existing-native ]; then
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
bc020231f06a310c27574e13d28adec1b23ed8f4ab0ca1a464c3f11a975b13be /cc_preprocess.h cc_preprocess.h replace-source
0a9d681564b827628d8b91ec2bf99b031e19339813e3c9221ebe0d28327b9cb7 /bin/cc cc.elf install
90746d518de370ffbb596e29cc77356c7f1bd91d203485349bdd6926e1e0cebc /cc.c cc.c replace-source
59960354eee4016d6f926562327152fd9ca3edc5e394e2a161f82487c5a531cf /ld.c ld.c replace-source
ccee11daecb863e5a98979c97357efd60ecc00105dcf0ae33f84dc15dbdf78fc /bin/ld ld.elf install
51e551c9c018781d482bce213b63fd25e595d20a3f051b5e2f9a2b02452840cc /cc_object.h cc_object.h replace-source
850a894a105849c02ace2a8524d7bddedfe53cf567d85e8b8d5b6ca3b47d50d4 /bin/cat cat.elf install
9d5d339f8c747f8c0b09b27c7d57e70bbb7f4c5b672ef4150d0a4c0417ffd3f5 /bin/cat cat.elf install
a2829e54c05b94189f047b8f039a32c1c311a849f63c7a758043f40780665060 /bin/ls ls.elf install
8fdf3fcfbb43468751214e499e4edc543f3324cebd45fca41e74499548c118f9 /bin/cc cc.elf install
506989b710d0b3fdcd596f7225454de9442d8e66889e9bdeb36c0e5c802ad95d /cc.c cc.c replace-source
46afe0b03f9b0966088846a69bfb0f6afb072dbf7e8efb8c79dd1bda5d9ef61a /bin/cc cc.elf install
59ded1739bc9c0db29cf34f23a33a267ce714b675130bbdabde1b7980f38037d /cc.c cc.c replace-source
39c4b3fda858a4cb892a3654cf506b095d69a763210815df7096c2247196a9bd /bin/sh sh.elf install
66388ee3edb616c9dbfc909580e5221cb47d4a4b17ab011806c15ed8fa5ed96c /bin/sh sh.elf install
STOCK
else
    if [ "$mode" = fresh ]; then
        disktool seed "$disk" /hello "$files/hello.elf"
    fi
    for name in cat ls spin ed cc; do
        disktool seed "$disk" "/bin/$name" "$files/$name.elf"
    done
    disktool source "$disk" /cc.c "$files/cc.c"
fi
if [ "$mode" != existing-shell ] && [ "$mode" != existing-native ]; then
    for name in init sh; do
        disktool seed-boot "$disk" "/bin/$name" "$files/$name.elf"
    done
    for name in grep wc; do
        disktool seed "$disk" "/bin/$name" "$files/$name.elf"
    done
    for name in echo mkdir rm touch write ps uname free uptime poweroff reboot; do
        disktool seed "$disk" "/bin/$name" "$files/core.elf"
    done
fi
if [ "$mode" != existing-native ]; then
    disktool seed "$disk" /bin/ld "$files/ld.elf"
    for name in mv fsck; do
        disktool seed "$disk" "/bin/$name" "$files/core.elf"
    done
    disktool source "$disk" /ld.c "$files/ld.c"
    for header in "$files"/cc_*.h; do
        disktool source "$disk" "/${header##*/}" "$header"
    done
    disktool mkdir "$disk" /src
    for source in "$files"/src/*; do
        disktool source "$disk" "/src/${source##*/}" "$source"
    done
fi
disktool source "$disk" /cc_spawn.h "$files/cc_spawn.h"
disktool source "$disk" /cc_elf_records.h "$files/cc_elf_records.h"
for name in as kcc elfld build-kernel; do
    disktool seed "$disk" "/bin/$name" "$files/$name.elf"
done
disktool seed "$disk" /bin/kernel-install "$files/core.elf"
for directory in kernel boot include; do
    disktool mkdir "$disk" "/$directory"
    for input in "$files/$directory"/*; do
        disktool source "$disk" "/$directory/${input##*/}" "$input"
    done
done
seed_development_tools
disktool mark-release "$disk"
