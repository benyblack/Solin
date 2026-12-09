#!/bin/sh
set -eu

disk=/data/solin.img
sample=/usr/share/solin/hello.elf
factory_kernels=/usr/share/solin/factory-kernels.sha256

factory_kernel() {
    digest=$(sha256sum "$1") || return 1
    if grep -q "^${digest%% *} " "$factory_kernels"; then
        return 0
    fi
    # GCC's temporary object names can differ across otherwise identical builds.
    canonical=$(LC_ALL=C sed -zE 's/^cc[[:alnum:]]{6}\.o$/ccXXXXXX.o/' "$1" | sha256sum) || return 1
    awk -v digest="${canonical%% *}" '$3 == digest { found = 1; exit } END { exit !found }' "$factory_kernels"
}

# The entry point holds the volume lock across disk edits and QEMU execution.
# Stage offline edits beside the image so a failed install leaves it intact.
edit_disk() (
    pending=$(mktemp /data/.solin-img.XXXXXX) || exit 1
    trap 'rm -f "$pending" "$pending.dependency" "$pending.accounts"' EXIT
    if [ -e "$disk" ]; then
        # Earlier releases only held QEMU's byte-range locks on the raw image.
        exec 9<>"$disk"
        flock --fcntl --nonblock 9 || { echo "Disk is in use." >&2; exit 1; }
        bytes=$(stat -c %s "$disk")
        case $bytes in
            8192|532480|67141632)
                disktool create "$pending" "$disk" || exit 1
                ;;
            *)
                cp --sparse=always "$disk" "$pending" || exit 1
                ;;
        esac
    else
        # A host directory mount hides the image bundled at /data/solin.img.
        disktool create "$pending" || exit 1
        solin-seed "$pending" || exit 1
        bytes=$(stat -c %s "$pending")
    fi
    release=$(disktool release "$pending") || exit 1
    case "$bytes:$release" in
        8192:*) solin-seed "$pending" fresh || exit 1 ;;
        532480:*) solin-seed "$pending" existing-program-disk || exit 1 ;;
        *:0) solin-seed "$pending" existing-userland || exit 1 ;;
        *:1) solin-seed "$pending" existing-shell || exit 1 ;;
        *:2) solin-seed "$pending" existing-native || exit 1 ;;
        *:[3-9]|*:[1-4][0-9]|*:50|*:51|*:52|*:53|*:54)
            solin-seed "$pending" "stock-v$release" || exit 1 ;;
        *:55) ;;
        *) echo "Unsupported system release $release." >&2; exit 1 ;;
    esac
    if [ "$(stat -c %s "$pending")" = 134217728 ]; then
        disktool boot-seed "$pending" /solin.elf || exit 1
    fi
    if [ "$release" -ge 3 ] && [ "$release" -lt 55 ] && [ "$bytes" != 134217728 ]; then
        # A previous upgrade may already have moved the confirmed kernel to B.
        # Only rotate factory slots, preserving custom kernels and managed releases.
        slot=$(disktool factory-upgrade-slot "$pending") || exit 1
        if [ -n "$slot" ]; then
            other=a
            [ "$slot" = b ] || other=b
            disktool extract "$pending" "/boot/kernel-$slot.elf" > "$pending.dependency" || exit 1
            if factory_kernel "$pending.dependency"; then
                if disktool extract "$pending" "/boot/kernel-$other.elf" > "$pending.dependency"; then
                    if ! factory_kernel "$pending.dependency"; then
                        slot=
                    fi
                else
                    [ "$?" = 3 ] || exit 1
                fi
                if [ -n "$slot" ]; then
                    disktool boot-install "$pending" /solin.elf || exit 1
                    backup=/data/solin-before-v25.img
                    case $release in
                        25) backup=/data/solin-before-v26.img ;;
                        26|27) backup=/data/solin-before-v28.img ;;
                        28) backup=/data/solin-before-v29.img ;;
                        29) backup=/data/solin-before-v30.img ;;
                        30|31) backup=/data/solin-before-v32.img ;;
                        32) backup=/data/solin-before-v33.img ;;
                        33) backup=/data/solin-before-v34.img ;;
                        34) backup=/data/solin-before-v35.img ;;
                        35) backup=/data/solin-before-v36.img ;;
                        36) backup=/data/solin-before-v37.img ;;
                        37) backup=/data/solin-before-v38.img ;;
                        38) backup=/data/solin-before-v39.img ;;
                        39) backup=/data/solin-before-v40.img ;;
                        40) backup=/data/solin-before-v41.img ;;
                        41) backup=/data/solin-before-v42.img ;;
                        42|43) backup=/data/solin-before-v44.img ;;
                        44|45) backup=/data/solin-before-v46.img ;;
                        46|47|48) backup=/data/solin-before-v49.img ;;
                        49|50) backup=/data/solin-before-v51.img ;;
                        51) backup=/data/solin-before-v52.img ;;
                        52) backup=/data/solin-before-v53.img ;;
                        53) backup=/data/solin-before-v54.img ;;
                        54) backup=/data/solin-before-v55.img ;;
                    esac
                    if [ ! -e "$backup" ]; then
                        ln "$disk" "$backup" || exit 1
                        sync -f /data || exit 1
                    fi
                fi
            fi
        fi
    fi
    install_dependency() {
        destination=$1 input=$2
        if disktool extract "$pending" "$destination" > "$pending.dependency"; then
            cmp -s "$input" "$pending.dependency" || {
                if [ "$destination" = /share/solin/sshd-start ] &&
                   [ "$(sha256sum "$pending.dependency" | cut -d' ' -f1)" = 83294aa19e8be95b3fc0f054dfe91f90d68f4478194b8cc8eddadb8c0c0beaa5 ]; then
                    disktool install-file "$pending" "$destination" "$input"
                    return
                fi
                echo "A different file already exists at $destination." >&2; return 1;
            }
        else
            [ "$?" = 3 ] || return 1
            disktool "${3:-install-file}" "$pending" "$destination" "$input"
        fi
    }
    install_accounts() (
        destination=$1 input=$2
        if disktool extract "$pending" "$destination" > "$pending.dependency"; then
            # Keep current accounts and reject aliases for an already allocated ID.
            awk -F: '
                FILENAME == ARGV[1] {
                    names[$1] = 1
                    if ($3 ~ /^[0-9]+$/) ids[$3 + 0] = 1
                    print
                    next
                }
                !($1 in names) {
                    if (($3 + 0) in ids) exit 1
                    names[$1] = ids[$3 + 0] = 1
                    print
                }
            ' "$pending.dependency" "$input" > "$pending.accounts" || {
                echo "An account ID in $destination is already in use." >&2
                exit 1
            }
            cmp -s "$pending.dependency" "$pending.accounts" ||
                disktool install-file "$pending" "$destination" "$pending.accounts"
        else
            [ "$?" = 3 ] || exit 1
            disktool source "$pending" "$destination" "$input"
        fi
    )
    install_tree() (
        tree=$1
        cd "$tree" || exit 1
        find . -mindepth 1 -type d | sort | while read -r dir; do
            disktool mkdir "$pending" "/${dir#./}" || exit 1
        done || exit 1
        find . -type f | while read -r file; do
            operation=install-file
            case "$file" in
                ./usr/bin/python3|./usr/libexec/git-core/git-remote-https) operation=install ;;
                ./etc/passwd|./etc/group)
                    install_accounts "/${file#./}" "$tree/${file#./}" || exit 1
                    continue ;;
                ./etc/mpv/mpv.conf|./etc/ssh/ssh_config|./etc/ssl/cert.pem|./etc/ssl/certs/ca-certificates.crt)
                    disktool source "$pending" "/${file#./}" "$tree/${file#./}" || exit 1
                    continue ;;
                ./usr/share/mime/*|./usr/share/icons/hicolor/*)
                    disktool source "$pending" "/${file#./}" "$tree/${file#./}" || exit 1
                    continue ;;
                ./usr/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache)
                    cache=/${file#./}
                    if disktool extract "$pending" "$cache" > "$pending.dependency"; then
                        if ! grep -q '^"svg" ' "$pending.dependency"; then
                            printf '\n' >> "$pending.dependency" || exit 1
                            cat "$tree/${file#./}" >> "$pending.dependency" || exit 1
                            disktool install-file "$pending" "$cache" "$pending.dependency" || exit 1
                        fi
                    else
                        [ "$?" = 3 ] || exit 1
                        disktool install-file "$pending" "$cache" "$tree/${file#./}" || exit 1
                    fi
                    continue ;;
            esac
            install_dependency "/${file#./}" "$tree/${file#./}" "$operation" || exit 1
        done
    )
    galculator=/usr/share/solin/galculator.elf
    if [ "$1" = install-galculator ]; then
        install_tree /usr/share/solin/gtk-support || exit 1
    elif [ "$release" -lt 45 ]; then
        if disktool extract "$pending" /bin/galculator > "$pending.dependency"; then
            previous=$(sha256sum "$pending.dependency") || exit 1
            install_tree /usr/share/solin/gtk-support || exit 1
            if [ "${previous%% *}" = f7bff4805138a85c215ab54acfc3b3326d21efd0dee3dc5a2c0d49459e9d4bfa ]; then
                disktool install "$pending" /bin/galculator "$galculator" || exit 1
            fi
        else
            [ "$?" = 3 ] || exit 1
        fi
    fi
    assets=/linux-apps
    case "$1" in
        install-xedit) assets=/linux-xapps; apps="xedit" ;;
        install-xmessage) assets=/linux-xapps; apps="xmessage" ;;
        install-xterm) assets=/linux-xapps; apps="busybox dash xterm" ;;
        install-xapps) assets=/linux-xapps; apps="busybox dash xmessage xterm xedit" ;;
        install-xeyes) assets=/linux-xeyes; apps="xeyes" ;;
        install-galculator) assets=/linux-gtk; apps="galculator" ;;
        install-mpv) assets=/linux-mpv; apps="mpv" ;;
        install-linux-apps) apps="tar sqlite3 curl" ;;
        install-tar|install-sqlite3|install-curl) apps=${1#install-} ;;
        install-dash) assets=/linux-dev-apps; apps="busybox dash" ;;
        install-make) assets=/linux-dev-apps; apps="busybox dash make" ;;
        install-git) assets=/linux-dev-apps; apps="busybox dash git" ;;
        install-linux-dev-apps) assets=/linux-dev-apps; apps="busybox dash make git" ;;
        install-nginx) assets=/linux-runtime-apps; apps="nginx" ;;
        install-runtime-curl) assets=/linux-runtime-apps; apps="curl" ;;
        install-git-https) assets=/linux-runtime-apps; apps="busybox dash git" ;;
        install-python3) assets=/linux-runtime-apps; apps="sqlite3 python3" ;;
        install-runtime-apps) assets=/linux-runtime-apps; apps="nginx curl busybox dash git sqlite3 python3" ;;
        install-dropbear) assets=/linux-ssh-apps; apps="busybox dash dropbear dropbearkey sftp-server" ;;
        install-ssh-client) assets=/linux-ssh-client-apps; apps="ssh ssh-keygen" ;;
        install-rsync) assets=/linux-rsync; apps="rsync" ;;
        install-tmux) assets=/linux-tmux; apps="tmux" ;;
        *) apps="" ;;
    esac
    if [ -n "$apps" ]; then
        (cd "$assets" && sha256sum --quiet -c SHA256SUMS) || exit 1
        libdir=/lib
        if [ "$1" = install-mpv ]; then
            # Keep the media build's libraries separate from SSH and desktop apps.
            for directory in /usr /usr/lib /usr/lib/mpv; do
                disktool mkdir "$pending" "$directory" || exit 1
            done
            libdir=/usr/lib/mpv
        else
            disktool mkdir "$pending" "$libdir" || exit 1
        fi
        if [ -d "$assets/extras/common" ]; then
            install_tree "$assets/extras/common" || exit 1
        fi
        for app in $apps; do
            while read -r lib; do
                case "$lib" in ''|*/*|.|..) exit 1 ;; esac
                if [ "$1" = install-mpv ]; then
                    disktool install-file "$pending" "$libdir/$lib" "$assets/lib/$lib" || exit 1
                else
                    install_dependency "$libdir/$lib" "$assets/lib/$lib" || exit 1
                fi
            done < "$assets/deps/$app"
            case "$1:$app" in
                install-dropbear:sftp-server)
                    # The packaged Dropbear dispatches the SSH subsystem here.
                    for directory in /usr /usr/lib /usr/lib/ssh; do
                        disktool mkdir "$pending" "$directory" || exit 1
                    done
                    disktool install "$pending" /usr/lib/ssh/sftp-server "$assets/bin/$app" || exit 1 ;;
                *:busybox|install-xterm:dash|install-xapps:dash|install-make:dash|install-git:dash|install-git-https:dash|install-dropbear:dash|install-python3:sqlite3)
                    install_dependency "/bin/$app" "$assets/bin/$app" install || exit 1 ;;
                install-galculator:galculator)
                    disktool install "$pending" /bin/galculator "$galculator" || exit 1 ;;
                *) disktool install "$pending" "/bin/$app" "$assets/bin/$app" || exit 1 ;;
            esac
            case "$app" in
                xterm|xmessage|xedit|xeyes|galculator|mpv) solin-seed "$pending" register-app "$app" || exit 1 ;;
                git)
                    # Alpine Git dispatches its SSH transport helpers by argv[0].
                    for helper in git-upload-pack git-receive-pack; do
                        disktool symlink "$pending" "/bin/$helper" git || exit 1
                    done
                    ;;
            esac
            if [ "$app" = xterm ]; then
                disktool mkdir "$pending" /usr || exit 1
                disktool mkdir "$pending" /usr/bin || exit 1
                for tool in cat stty; do
                    disktool symlink "$pending" "/usr/bin/$tool" /bin/busybox || exit 1
                done
            fi
            if [ -d "$assets/extras/$app" ]; then
                install_tree "$assets/extras/$app" || exit 1
            elif [ "$app" = git ] && [ -d "$assets/usr" ]; then
                (cd "$assets" && find usr -type d | sort | while read -r dir; do
                    disktool mkdir "$pending" "/$dir" || exit 1
                done) || exit 1
                (cd "$assets" && find usr -type f | while read -r file; do
                    install_dependency "/$file" "$assets/$file" || exit 1
                done) || exit 1
            fi
        done
    fi
    if [ "$1" = install-dropbear ]; then
        solin-configure-ssh "$pending" /input/authorized_key || exit 1
    fi
    if [ "$1" = install-tmux ]; then
        if temporary=$(disktool stat "$pending" /tmp); then
            case "$temporary" in
                "dir "*) ;;
                *) echo "/tmp is occupied by a non-directory entry." >&2; exit 1 ;;
            esac
        else
            [ "$?" = 3 ] || exit 1
            disktool mkdir "$pending" /tmp || exit 1
            disktool set-permissions "$pending" /tmp 0:0:1777 || exit 1
        fi
    fi
    if [ "$1" = install-ssh-client ]; then
        if disktool stat "$pending" /etc/passwd >/dev/null; then
            :
        else
            [ "$?" = 3 ] || exit 1
            # A disk with just the client still needs an account for getpwuid(0).
            if disktool stat "$pending" /root >/dev/null; then
                disktool mkdir "$pending" /root || exit 1
            else
                [ "$?" = 3 ] || exit 1
                disktool mkdir "$pending" /root || exit 1
                disktool set-permissions "$pending" /root 0:0:700 || exit 1
            fi
            disktool source "$pending" /etc/passwd "$assets/passwd" || exit 1
        fi
    fi
    if [ "$1" = install-film ]; then
        disktool install "$pending" /bin/film-decode /film-assets/film-decode || exit 1
        solin-seed "$pending" register-app film || exit 1
    fi
    if [ "$1" = install-htop ]; then
        for dir in /lib /etc/terminfo /etc/terminfo/x; do
            disktool mkdir "$pending" "$dir" || exit 1
        done
        for path in /lib/ld-musl-aarch64.so.1 /lib/libncursesw.so.6 \
                    /etc/terminfo/x/xterm /etc/terminfo/x/xterm-256color; do
            install_dependency "$path" "/htop-files/${path##*/}" || exit 1
        done
        disktool install "$pending" /bin/htop /htop-files/htop || exit 1
    elif [ "$1" = install-file ]; then
        disktool install-file "$pending" "$2" "$3" || exit 1
    elif [ "$1" = install ]; then
        disktool install "$pending" "$2" "$3" || exit 1
    fi
    # An older kernel cannot read the indirect block maps used above 2 MiB.
    # Retain the original inode before atomically publishing the upgraded image.
    if [ "$release" -lt 15 ] && [ ! -e /data/solin-before-v15.img ]; then
        ln "$disk" /data/solin-before-v15.img || exit 1
        sync -f /data || exit 1
    fi
    # Preserve the last disk readable by kernels without long-name support.
    if [ "$release" -lt 16 ] && [ ! -e /data/solin-before-v16.img ]; then
        ln "$disk" /data/solin-before-v16.img || exit 1
        sync -f /data || exit 1
    fi
    sync -f "$pending" && mv "$pending" "$disk" && sync -f /data
)

case ${1:-} in
    install-film|install-xmessage|install-xterm|install-xedit|install-xapps|install-xeyes|install-galculator|install-mpv|install-linux-apps|install-tar|install-sqlite3|install-curl|install-linux-dev-apps|install-dash|install-make|install-git|install-nginx|install-runtime-curl|install-git-https|install-python3|install-runtime-apps|install-dropbear|install-ssh-client|install-rsync|install-tmux) edit_disk "$1"; exit ;;
esac
if [ "${1:-}" = install-htop ]; then
    edit_disk install-htop
    exit
fi
if [ "${1:-}" = install-file ]; then
    edit_disk install-file "${2:?missing destination path}" "${3:?missing input file}"
    exit
fi
if [ "${1:-}" = install ]; then
    edit_disk install "${2:?missing program name}" "${3:-$sample}"
    exit
fi
case $(stat -c %s "$disk") in
    8192|532480|67141632) edit_disk upgrade ;;
    *)
        release=$(disktool release "$disk")
        if [ "$release" != 55 ]; then edit_disk upgrade; fi
        ;;
esac
if [ "${1:-}" = gui-hvf-viewer ] || [ "${1:-}" = gui-hvf-prepare ]; then
    resolution=${SOLIN_RESOLUTION:-}
    if [ -z "$resolution" ]; then
        resolution=640x480
        # The stock Scientific keypad needs 717 pixels before the window border.
        if disktool extract "$disk" /bin/galculator >/dev/null 2>&1; then
            resolution=1024x768
        fi
    fi
    printf '%s\n' "$resolution" > /host/resolution
    cp /usr/share/solin/ram-mib /host/ram-mib
    cp /boot.elf /host/boot.pending
    mv /host/boot.pending /host/boot.elf
    # Keep the volume lock while the native window owns the disk on the host.
    if [ "$1" = gui-hvf-prepare ]; then exec sleep infinity; fi
    exec python3 /usr/local/bin/solin-gui-server
fi
qemu=qemu-system-aarch64
cpus=${SOLIN_CPUS:-1}
case "$cpus" in
    1|2) ;;
    *) echo "SOLIN_CPUS accepts 1 or 2." >&2; exit 1 ;;
esac
# Docker publishes this port only on the host's loopback interface.
ssh_channel=,hostfwd=tcp:0.0.0.0:2222-10.0.2.15:22
# Both graphical and serial peers use the same private Ethernet link.
peer_network() {
    case "$1" in
        a) backend=server=on; mac=52:54:00:53:00:01 ;;
        b) backend=server=off,reconnect-ms=250; mac=52:54:00:53:00:02 ;;
        *) echo "Invalid peer endpoint." >&2; exit 1 ;;
    esac
    wire="stream,id=wire,$backend,addr.type=unix,addr.path=/link/solin.sock"
}
case ${1:-} in
    ssh-vm)
        shift
        set -- -netdev "user,id=ssh,restrict=on$ssh_channel" \
            -device virtio-net-device,netdev=ssh,mac=52:54:00:53:15:02 "$@"
        ;;
    gui)
        shift
        qemu=/usr/bin/solin-qemu-gui
        case ${SOLIN_RESOLUTION:-640x480} in
            640x480) xres=640; yres=480 ;;
            1024x768) xres=1024; yres=768 ;;
            *) echo "SOLIN_RESOLUTION accepts 640x480 or 1024x768." >&2; exit 1 ;;
        esac
        channels=
        mac=52:54:00:53:15:01
        if [ "${SOLIN_FILM_ATTACHED:-0}" = 1 ]; then
            channels=',guestfwd=tcp:10.0.2.4:8040-cmd:python3 /usr/local/bin/solin-film-range /input/film.mp4'
        fi
        if [ -f /run/solin-metal.json ]; then
            ram=$(cat /usr/share/solin/ram-mib)
            if [ "$ram" -ge 400 ]; then
                memory=/tmp/solin-gui-ram
                truncate -s "${ram}M" "$memory"
                python3 /usr/local/bin/solin-gpu-mailbox "$memory" init
                python3 /usr/local/bin/solin-gpu-mailbox "$memory" serve &
                set -- -object "memory-backend-file,id=guiram,size=${ram}M,mem-path=$memory,share=on" \
                    -machine memory-backend=guiram "$@"
            fi
            channels="$channels,guestfwd=tcp:10.0.2.4:8041-cmd:python3 /usr/local/bin/solin-metal-bridge relay"
        fi
        if [ "${SOLIN_SSH_FORWARD:-0}" = 1 ]; then
            channels="$channels$ssh_channel"
            mac=52:54:00:53:15:02
        fi
        if [ -n "${SOLIN_PEER:-}" ]; then
            peer_network "$SOLIN_PEER"
            set -- -netdev "$wire" -device "virtio-net-device,netdev=wire,mac=$mac" "$@"
        elif [ -n "$channels" ]; then
            set -- -netdev "user,id=gui,restrict=on$channels" \
                -device virtio-net-device,netdev=gui,mac=$mac "$@"
        fi
        audio_socket=/tmp/solin-pcm.sock
        python3 /usr/local/bin/solin-gui-server "$audio_socket" >/tmp/solin-viewer.log 2>&1 &
        set -- -vnc 0.0.0.0:0 \
            -device "virtio-gpu-device,xres=$xres,yres=$yres" \
            -chardev "socket,id=pcm,path=$audio_socket,server=on,wait=off" \
            -device virtio-serial-device,max_ports=1 \
            -device virtconsole,chardev=pcm \
            -device virtio-keyboard-device -device virtio-tablet-device "$@"
        ;;
    lan-a|lan-b)
        case $1 in
            lan-a) tap=solin-a; mac=52:54:00:53:00:01 ;;
            lan-b) tap=solin-b; mac=52:54:00:53:00:02 ;;
        esac
        shift
        set -- -netdev "tap,id=wire,ifname=$tap,script=no,downscript=no" \
            -device "virtio-net-device,netdev=wire,mac=$mac" "$@"
        ;;
    peer-a|peer-b)
        # Docker networking is disabled for both peers. The Unix socket
        # connects their QEMU NICs, and each peer has its own persistent disk.
        peer_network "${1#peer-}"
        shift
        set -- -netdev "$wire" \
            -device "virtio-net-device,netdev=wire,mac=$mac" "$@"
        ;;
esac
exec "$qemu" -machine virt,gic-version=2,highmem-ecam=off -device i6300esb,addr=1 -action watchdog=reset -cpu cortex-a53 -smp "$cpus" -m "$(cat /usr/share/solin/ram-mib)M" \
    -nodefaults -display none -serial stdio -monitor none -nic none \
    -global virtio-mmio.force-legacy=false \
    -drive "if=none,id=storage,file=$disk,format=raw,cache=writethrough" \
    -device virtio-blk-device,drive=storage \
    -object rng-random,id=entropy,filename=/dev/urandom -device virtio-rng-device,rng=entropy \
    -kernel /boot.elf "$@"
