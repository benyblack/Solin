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
    trap 'rm -f "$pending" "$pending.dependency"' EXIT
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
        *:3|*:4|*:5|*:6|*:7|*:8|*:9|*:10|*:11|*:12|*:13|*:14|*:15|*:16|*:17|*:18|*:19|*:20|*:21)
            case $release in
                3) factory_hash=fc9048fc4643fb8577e693a410327b4f2b69a41a314847626ca18f3c072c2f79 ;;
                4) factory_hash=b1f6148dcf81bd032c63fa3945aa82fea9ffb713898edd5262206c078b8e04c7 ;;
                5) factory_hash=4d003c83051e7906624da2d80e47cc3d323cebf683e277d157c9de52d67114c1 ;;
                6) factory_hash=5b76a84fc7c0c1061a0f0c799e4db166cba36e1199cb87b7cac746a488baccb0 ;;
                7) factory_hash=8aee692d1b25514336b40793d4f711fdd029bf8f4c9c1dd79bb9507c76be34bb ;;
                8) factory_hash=5b1ce3bc15f3b6829a6fce3bab51b0f91666f7b33088b4c4c4cae8e10d54451e ;;
                9) factory_hash=5f37e8f3a11fef42476b2ac06b0b61a875391938d831cb47b1f87026e4f99ca2 ;;
                10) factory_hash=38dfd817ee470dfdf1fa57fd20ee93057506a1f8551a3f2e2be67fee1eff2bf5 ;;
                11) factory_hash=7db0899abd7f331441e0f171127cdb2ee61cec774e58ee226b7aa9e6b70e64ce ;;
                12) factory_hash=020a2625f8a08326c6830421afb7b27c7abd32dc3c1ea855d3c11f7e4644cec1 ;;
                13) factory_hash=127819c29ab4891baac4ba59378cb0c35ba539c481c42ab40b842bc9bec87c1b ;;
                21) factory_hash=ac31651565730208b14e6ab50ad6fdd2a0c40d536edf36f4142a95b330e8c70d ;;
                20) factory_hash=0c530a68fa7637e02c7b1e3c3128c9282dbbce6eb96f8ba3f2a5fc205a40a612 ;;
                19) factory_hash=1b5854084a54f268e4a65494664a3a90a3d8be18afefef375b1f9d1a556c59fb ;;
                18) factory_hash=5ccffe7ffa2d885319e2beb4aa97f09fe77e8552fab60fc43c0585fc7812b56f ;;
                17) factory_hash=dcd5f63bb2f44fac5c8a25dd4c865e29b34e1aaa99e23cf2f6863975de34a2af ;;
                16) factory_hash=0eab6a086c47c4dace689c0962fcc800751798cb3834ba6900dc5362359b5d43 ;;
                15) factory_hash=b01a483a6e6f3bf44ba8dced19dde7e2e606686bca46ead04a539f52b87c09b8 ;;
                14) factory_hash=a1b583ad6e16da584f70d5ed007451ee31b44964b98abc79d5ccc1943a6f6364 ;;
            esac
            solin-seed "$pending" "stock-v$release" || exit 1
            # A pristine stock kernel can take a normal trial upgrade. Keep
            # customized kernels and pending or previous slots under user control.
            state=$(disktool boot-status "$pending") || exit 1
            if [ "$state" = "confirmed A" ]; then
                if disktool extract "$pending" /boot/kernel-b.elf > /dev/null; then
                    :
                else
                    [ "$?" = 3 ] || exit 1
                    factory=$(disktool extract "$pending" /boot/kernel-a.elf | sha256sum)
                    if [ "${factory%% *}" = "$factory_hash" ]; then
                        disktool boot-install "$pending" /solin.elf || exit 1
                    fi
                fi
            fi ;;
        *:22) ;;
        *) echo "Unsupported system release $release." >&2; exit 1 ;;
    esac
    if [ "$(stat -c %s "$pending")" = 134217728 ]; then
        disktool boot-seed "$pending" /solin.elf || exit 1
    fi
    install_dependency() {
        destination=$1 input=$2
        if disktool extract "$pending" "$destination" > "$pending.dependency"; then
            cmp -s "$input" "$pending.dependency" || {
                echo "A different file already exists at $destination." >&2; return 1;
            }
        else
            [ "$?" = 3 ] || return 1
            disktool "${3:-install-file}" "$pending" "$destination" "$input"
        fi
    }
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
                ./etc/passwd|./etc/group|./etc/ssl/cert.pem|./etc/ssl/certs/ca-certificates.crt)
                    disktool source "$pending" "/${file#./}" "$tree/${file#./}" || exit 1
                    continue ;;
            esac
            install_dependency "/${file#./}" "$tree/${file#./}" "$operation" || exit 1
        done
    )
    assets=/linux-apps
    case "$1" in
        install-xedit) assets=/linux-xapps; apps="xedit" ;;
        install-xmessage) assets=/linux-xapps; apps="xmessage" ;;
        install-xterm) assets=/linux-xapps; apps="busybox dash xterm" ;;
        install-xapps) assets=/linux-xapps; apps="busybox dash xmessage xterm xedit" ;;
        install-xeyes) assets=/linux-xeyes; apps="xeyes" ;;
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
        *) apps="" ;;
    esac
    if [ -n "$apps" ]; then
        (cd "$assets" && sha256sum --quiet -c SHA256SUMS) || exit 1
        disktool mkdir "$pending" /lib || exit 1
        if [ -d "$assets/extras/common" ]; then
            install_tree "$assets/extras/common" || exit 1
        fi
        for app in $apps; do
            while read -r lib; do
                case "$lib" in ''|*/*|.|..) exit 1 ;; esac
                install_dependency "/lib/$lib" "$assets/lib/$lib" || exit 1
            done < "$assets/deps/$app"
            case "$1:$app" in
                *:busybox|install-xterm:dash|install-xapps:dash|install-make:dash|install-git:dash|install-git-https:dash|install-python3:sqlite3)
                    install_dependency "/bin/$app" "$assets/bin/$app" install || exit 1 ;;
                *) disktool install "$pending" "/bin/$app" "$assets/bin/$app" || exit 1 ;;
            esac
            case "$app" in
                xterm|xmessage|xedit|xeyes) solin-seed "$pending" register-app "$app" || exit 1 ;;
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
    if [ "$1" = install-film ]; then
        disktool install "$pending" /bin/film-decode /film-assets/film-decode || exit 1
        solin-seed "$pending" register-app film || exit 1
    fi
    if [ "$1" = install-htop ]; then
        for dir in /lib /etc/terminfo /etc/terminfo/x; do
            disktool mkdir "$pending" "$dir" || exit 1
        done
        for path in /lib/ld-musl-aarch64.so.1 /lib/libncursesw.so.6 /etc/terminfo/x/xterm; do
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
    install-film|install-xmessage|install-xterm|install-xedit|install-xapps|install-xeyes|install-linux-apps|install-tar|install-sqlite3|install-curl|install-linux-dev-apps|install-dash|install-make|install-git|install-nginx|install-runtime-curl|install-git-https|install-python3|install-runtime-apps) edit_disk "$1"; exit ;;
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
        if [ "$release" != 22 ]; then edit_disk upgrade; fi
        ;;
esac
case ${1:-} in
    gui)
        shift
        if [ "${SOLIN_FILM_ATTACHED:-0}" = 1 ]; then
            set -- -netdev 'user,id=film,restrict=on,guestfwd=tcp:10.0.2.4:8040-cmd:python3 /usr/local/bin/solin-film-range /input/film.mp4' \
                -device virtio-net-device,netdev=film,mac=52:54:00:53:15:01 "$@"
        fi
        audio_socket=/tmp/solin-pcm.sock
        python3 /usr/local/bin/solin-gui-server "$audio_socket" >/tmp/solin-viewer.log 2>&1 &
        set -- -vnc 0.0.0.0:0 \
            -device virtio-gpu-device,xres=640,yres=480 \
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
        case $1 in
            peer-a) backend='server=on'; mac=52:54:00:53:00:01 ;;
            peer-b) backend='server=off,reconnect-ms=250'; mac=52:54:00:53:00:02 ;;
        esac
        shift
        set -- -netdev "stream,id=wire,$backend,addr.type=unix,addr.path=/link/solin.sock" \
            -device "virtio-net-device,netdev=wire,mac=$mac" "$@"
        ;;
esac
exec qemu-system-aarch64 -machine virt,gic-version=2,highmem-ecam=off -device i6300esb,addr=1 -action watchdog=reset -cpu cortex-a53 -smp 1 -m "$(cat /usr/share/solin/ram-mib)M" \
    -nodefaults -display none -serial stdio -monitor none -nic none \
    -global virtio-mmio.force-legacy=false \
    -drive "if=none,id=storage,file=$disk,format=raw,cache=writethrough" \
    -device virtio-blk-device,drive=storage \
    -object rng-random,id=entropy,filename=/dev/urandom -device virtio-rng-device,rng=entropy \
    -kernel /boot.elf "$@"
