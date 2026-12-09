#!/bin/sh
set -eu

if [ "$(uname -s)-$(uname -m)" != Darwin-arm64 ]; then
    echo "SOLIN_ACCEL=hvf requires an Apple silicon Mac." >&2
    exit 1
fi
default_disk=
case ${SOLIN_VOLUME:-} in
    '') SOLIN_VOLUME=$HOME/Solin-HVF; default_disk=1 ;;
    /*) ;;
    *) echo "Set SOLIN_VOLUME to an absolute directory for the host-backed Solin disk." >&2; exit 1 ;;
esac
if [ -n "${SOLIN_FILM:-}${SOLIN_SSH_PORT:-}${SOLIN_PEER:-}" ] ||
   [ "${SOLIN_GPU:-off}" = metal ]; then
    echo "Use the Docker GUI for film, SSH, peers, or Metal." >&2
    exit 1
fi
case ${SOLIN_RESOLUTION:-} in
    ''|640x480|1024x768) ;;
    *) echo "SOLIN_RESOLUTION accepts 640x480 or 1024x768." >&2; exit 1 ;;
esac
cpus=${SOLIN_CPUS:-1}
case "$cpus" in
    1|2) ;;
    *) echo "SOLIN_CPUS accepts 1 or 2." >&2; exit 1 ;;
esac
video_width=${SOLIN_HVF_VIDEO_WIDTH:-480}
case "$video_width" in
    480|640) ;;
    *) echo "SOLIN_HVF_VIDEO_WIDTH accepts 480 or 640." >&2; exit 1 ;;
esac
display=${SOLIN_HVF_DISPLAY:-vnc}
case "$display" in
    vnc|cocoa) ;;
    *) echo "SOLIN_HVF_DISPLAY accepts vnc or cocoa." >&2; exit 1 ;;
esac

qemu=${SOLIN_QEMU:-}
qemu_data=
solin_qemu=${SOLIN_HVF_INSTALL_DIR:-"$HOME/Library/Application Support/Solin"}
supports_display() {
    "$1" -accel help 2>/dev/null | grep -Fxq hvf &&
        { [ "$display" = vnc ] || "$1" -display help 2>/dev/null | grep -Fxq cocoa; }
}
if [ -z "$qemu" ] && [ -x "$solin_qemu/qemu-system-aarch64" ] &&
   [ -r "$solin_qemu/keymaps/en-us" ] &&
   supports_display "$solin_qemu/qemu-system-aarch64"; then
    qemu=$solin_qemu/qemu-system-aarch64
    qemu_data=$solin_qemu
fi
if [ -z "$qemu" ]; then
    candidate=$(command -v qemu-system-aarch64 || :)
    if [ -n "$candidate" ] && supports_display "$candidate"; then
        qemu=$candidate
    fi
fi
utm=/Applications/UTM.app/Contents
frameworks=$utm/Frameworks
qemu_library=$frameworks/qemu-aarch64-softmmu.framework/qemu-aarch64-softmmu
if [ -z "$qemu" ] && [ ! -f "$qemu_library" ]; then
    if [ "${1:-}" = auto ] && [ "$display" = vnc ]; then
        echo "No HVF-capable QEMU or UTM found. Using the Docker GUI." >&2
        # Pass an empty volume through so Docker uses its named default disk.
        if [ -n "$default_disk" ]; then SOLIN_VOLUME=; fi
        SOLIN_VOLUME="$SOLIN_VOLUME" SOLIN_ACCEL=tcg exec sh tools/gui.sh
    fi
    echo "Run make build-hvf, install UTM, or set SOLIN_QEMU to an HVF-capable qemu-system-aarch64." >&2
    exit 1
fi

scratch=$(mktemp -d)
viewer=
guest=
audio_pid=
cleanup() {
    if [ -n "$guest" ]; then
        kill "$guest" 2>/dev/null || :
        wait "$guest" 2>/dev/null || :
    fi
    if [ -n "$audio_pid" ]; then
        kill "$audio_pid" 2>/dev/null || :
        wait "$audio_pid" 2>/dev/null || :
    fi
    if [ -n "$viewer" ]; then docker rm -f "$viewer" >/dev/null 2>&1 || :; fi
    rm -rf "$scratch"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

if [ -z "$qemu" ]; then
    export SOLIN_QEMU_LIBRARY="$qemu_library"
    qemu=$scratch/qemu
    xcrun cc -O2 "-Wl,-rpath,$frameworks" tools/qemu-host.c -o "$qemu"
    codesign -s - --entitlements tools/qemu-hvf.entitlements "$qemu"
    qemu_data=$utm/Resources/qemu
fi
if [ "$display" = cocoa ]; then
    if ! "$qemu" -display help 2>/dev/null | grep -Fxq cocoa; then
        echo "This QEMU lacks a Cocoa display. Run make build-hvf with the updated launcher." >&2
        exit 1
    fi
    xcrun swiftc -O tools/hvf-audio.swift -o "$scratch/solin-audio"
fi
case ${SOLIN_HVF_NETWORK:-0} in
    0) ;;
    1)
        if ! "$qemu" -machine virt -netdev help 2>&1 | grep -Fxq user; then
            echo "This QEMU lacks user networking. Run make build-hvf with libslirp installed." >&2
            exit 1
        fi
        ;;
    *) echo "SOLIN_HVF_NETWORK accepts 0 or 1." >&2; exit 1 ;;
esac
case ${SOLIN_HVF_VIDEO:-0} in
    0) ;;
    1)
        if [ "${SOLIN_HVF_NETWORK:-0}" != 1 ]; then
            echo "SOLIN_HVF_VIDEO=1 requires SOLIN_HVF_NETWORK=1." >&2
            exit 1
        fi
        if ! pkg-config --exists libavcodec libavutil libswscale; then
            echo "Install FFmpeg and pkg-config on the Mac to enable SOLIN_HVF_VIDEO." >&2
            exit 1
        fi
        # pkg-config supplies a list of compiler and linker arguments.
        xcrun cc -std=c11 -O2 -Wall -Wextra -Werror -Iinclude tools/hvf-video.c \
            $(pkg-config --cflags --libs libavcodec libavutil libswscale) -lz -o "$scratch/solin-video"
        ;;
    *) echo "SOLIN_HVF_VIDEO accepts 0 or 1." >&2; exit 1 ;;
esac
set --
if [ -n "$qemu_data" ]; then set -- -L "$qemu_data" "$@"; fi

image=${SOLIN_TEST_IMAGE:-solin-vm}
mkdir -p "$SOLIN_VOLUME"
volume=$(cd "$SOLIN_VOLUME" && pwd -P)
if [ ! -f "$volume/solin.img" ]; then
    import_volume=${SOLIN_IMPORT_VOLUME:-}
    optional_import=
    if [ -z "$import_volume" ] && [ -n "$default_disk" ] &&
       docker volume inspect solin-data >/dev/null 2>&1; then
        import_volume=solin-data
        optional_import=1
    fi
    seed_disk() {
        docker run --rm --network none -v "$volume:/host-data" \
            --env "SOLIN_OPTIONAL_IMPORT=$optional_import" "$@" --entrypoint flock "$image" \
            --no-fork --nonblock /host-data/.solin.lock sh -ec '
                if [ ! -e /host-data/solin.img ]; then
                    source=/data/solin.img
                    if [ -d /import ]; then
                        exec 9>/import/.solin.lock
                        flock --nonblock 9 || { echo "Stop the source Solin VM before importing its disk." >&2; exit 1; }
                        if [ -f /import/solin.img ] || [ -z "$SOLIN_OPTIONAL_IMPORT" ]; then
                            source=/import/solin.img
                        fi
                    fi
                    pending=$(mktemp /host-data/.solin-seed.XXXXXX)
                    trap "rm -f \"\$pending\"" EXIT
                    cp --sparse=always "$source" "$pending"
                    sync -f "$pending"
                    mv "$pending" /host-data/solin.img
                    sync -f /host-data
                fi'
    }
    if [ -n "$import_volume" ]; then
        docker volume inspect "$import_volume" >/dev/null
        seed_disk -v "$import_volume:/import"
    else
        seed_disk
    fi
fi

if [ "$display" = cocoa ]; then
    # The lock container prepares the disk and boot files without a viewer or network.
    viewer=$(docker create --network none -v "$volume:/data" -v "$scratch:/host" \
        --env "SOLIN_RESOLUTION=${SOLIN_RESOLUTION:-}" "$image" gui-hvf-prepare)
    pcm_socket=$scratch/pcm.sock
    pcm_path=$(printf '%s' "$pcm_socket" | sed 's/,/,,/g')
    set -- "$@" -name Solin -display cocoa \
        -chardev "socket,id=pcm,path=$pcm_path,server=on,wait=off"
else
    ports=$(python3 -c 'import socket
with socket.socket() as vnc, socket.socket() as audio:
    vnc.bind(("127.0.0.1", 0))
    audio.bind(("127.0.0.1", 0))
    print(vnc.getsockname()[1], audio.getsockname()[1])')
    vnc=${SOLIN_VNC_PORT:-${ports% *}}
    audio=${ports#* }
    if [ "$audio" = "$vnc" ]; then audio=${ports% *}; fi
    case "$vnc" in
        ''|*[!0-9]*) echo "SOLIN_VNC_PORT must be between 5900 and 65535." >&2; exit 1 ;;
    esac
    if [ "$vnc" -lt 5900 ] || [ "$vnc" -gt 65535 ]; then
        echo "SOLIN_VNC_PORT must be between 5900 and 65535." >&2
        exit 1
    fi
    viewer=$(docker create -v "$volume:/data" -v "$scratch:/host" \
        --publish "127.0.0.1:${SOLIN_WEB_PORT:-}:6080" \
        --env SOLIN_VNC_HOST=host.docker.internal --env "SOLIN_VNC_BACKEND_PORT=$vnc" \
        --env SOLIN_AUDIO_HOST=host.docker.internal --env "SOLIN_AUDIO_BACKEND_PORT=$audio" \
        --env "SOLIN_RESOLUTION=${SOLIN_RESOLUTION:-}" "$image" gui-hvf-viewer)
    set -- "$@" -display none -vnc "127.0.0.1:$((vnc - 5900))" \
        -chardev "socket,id=pcm,host=127.0.0.1,port=$audio,server=on,wait=off"
fi
docker start "$viewer" >/dev/null
for attempt in $(seq 1 200); do
    [ ! -f "$scratch/boot.elf" ] || break
    if [ "$(docker inspect -f '{{.State.Running}}' "$viewer")" != true ]; then
        docker logs "$viewer" >&2
        echo "Could not prepare the Solin disk for hardware acceleration." >&2
        exit 1
    fi
    sleep 0.1
done
[ -f "$scratch/boot.elf" ] || { echo "Could not prepare the Solin boot image." >&2; exit 1; }

resolution=${SOLIN_RESOLUTION:-640x480}
if [ -f "$scratch/resolution" ]; then resolution=$(cat "$scratch/resolution"); fi
case "$resolution" in
    640x480) xres=640; yres=480; viewer_resize=scale ;;
    1024x768) xres=1024; yres=768; viewer_resize=off ;;
    *) echo "Invalid display resolution from the Solin viewer." >&2; exit 1 ;;
esac

if [ "${SOLIN_HVF_NETWORK:-0}" = 1 ]; then
    forward=
    if [ "${SOLIN_HVF_VIDEO:-0}" = 1 ]; then
        command=$(python3 -c 'import shlex, sys
print(shlex.quote(sys.argv[1]).replace(",", ",,"))' "$scratch/solin-video")
        forward=",guestfwd=tcp:10.0.2.4:8052-cmd:$command $video_width"
    fi
    # The guest uses a reserved MAC to select the SLIRP IPv4 profile.
    set -- "$@" -netdev "user,id=network,ipv6=off$forward" \
        -device virtio-net-device,netdev=network,mac=52:54:00:53:15:03
fi

disk=$(printf '%s' "$volume/solin.img" | sed 's/,/,,/g')
exec 3<&0
"$qemu" "$@" -machine virt,gic-version=2,highmem-ecam=off -accel hvf -cpu host \
    -device i6300esb,addr=1 -action watchdog=reset -smp "$cpus" -m "$(cat "$scratch/ram-mib")M" \
    -nodefaults -serial stdio -monitor none -nic none \
    -global virtio-mmio.force-legacy=false \
    -drive "if=none,id=storage,file=$disk,format=raw,cache=writethrough" \
    -device virtio-blk-device,drive=storage \
    -object rng-random,id=entropy,filename=/dev/urandom -device virtio-rng-device,rng=entropy \
    -device "virtio-gpu-device,xres=$xres,yres=$yres" \
    -device virtio-keyboard-device -device virtio-tablet-device \
    -device virtio-serial-device,max_ports=1 -device virtconsole,chardev=pcm \
    -kernel "$scratch/boot.elf" <&3 3<&- &
guest=$!
exec 3<&-

if [ "$display" = cocoa ]; then
    "$scratch/solin-audio" "$pcm_socket" </dev/null &
    audio_pid=$!
    printf '\nSolin desktop: Cocoa window\nAcceleration: HVF\nDisk: %s\n\n' "$volume"
else
    web=$(docker port "$viewer" 6080/tcp)
    url="http://$web/vnc.html?autoconnect=1&resize=$viewer_resize"
    if python3 -c 'import socket, sys, time
for _ in range(100):
    try:
        with socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=0.25):
            sys.exit(0)
    except OSError:
        time.sleep(0.05)
sys.exit(1)' "$vnc"; then
        printf '\nSolin desktop: %s\nVNC: 127.0.0.1:%s\nAcceleration: HVF\nDisk: %s\n\n' "$url" "$vnc" "$volume"
        if [ "${SOLIN_GUI_OPEN:-1}" = 1 ]; then
            open "$url" </dev/null >/dev/null 2>&1 || :
        fi
    else
        echo "QEMU did not start its VNC listener." >&2
        exit 1
    fi
fi
wait "$guest"
guest=
