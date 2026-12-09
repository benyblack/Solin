#!/bin/sh
# Docker assigns unused host ports and keeps the QEMU serial console attached.
set -eu
case ${SOLIN_ACCEL:-auto} in
    auto)
        if [ "$(uname -s)-$(uname -m)" = Darwin-arm64 ] &&
           [ -z "${SOLIN_FILM:-}${SOLIN_SSH_PORT:-}${SOLIN_PEER:-}" ] &&
           [ "${SOLIN_GPU:-off}" = off ]; then
            case ${SOLIN_VOLUME:-} in
                ''|/*) exec sh tools/gui-hvf.sh auto ;;
            esac
        fi
        ;;
    hvf) exec sh tools/gui-hvf.sh ;;
    tcg) ;;
    *) echo "Use SOLIN_ACCEL=auto, SOLIN_ACCEL=tcg, or SOLIN_ACCEL=hvf." >&2; exit 1 ;;
esac
if [ "${SOLIN_HVF_DISPLAY:-vnc}" != vnc ]; then
    echo "SOLIN_HVF_DISPLAY=cocoa requires the hardware-accelerated GUI on Apple silicon." >&2
    exit 1
fi
set --
vm=
metal_dir=
metal_pid=
cleanup() {
    if [ -n "$metal_pid" ]; then
        kill "$metal_pid" 2>/dev/null || :
        wait "$metal_pid" 2>/dev/null || :
    fi
    if [ -n "$metal_dir" ]; then rm -rf "$metal_dir"; fi
    # A failed port mapping may leave the container in Created.
    if [ -n "$vm" ] && [ "$(docker inspect -f '{{.State.Status}}' "$vm" 2>/dev/null)" = created ]; then
        docker rm "$vm" >/dev/null 2>&1 || :
    fi
}
trap cleanup EXIT
trap 'exit 1' HUP TERM
if [ -n "${SOLIN_FILM:-}" ]; then
    [ -f "$SOLIN_FILM" ] && [ -r "$SOLIN_FILM" ] || { echo "Cannot read movie: $SOLIN_FILM" >&2; exit 1; }
    film=$(realpath "$SOLIN_FILM")
    set -- --volume "$film:/input/film.mp4:ro" --env SOLIN_FILM_ATTACHED=1
fi
case ${SOLIN_GPU:-} in
    metal)
        if [ "$(uname -s)-$(uname -m)" != Darwin-arm64 ]; then
            echo "SOLIN_GPU=metal requires an Apple silicon Mac." >&2; exit 1
        fi
        metal_dir=$(mktemp -d)
        xcrun swiftc -O tools/metal-render.swift -o "$metal_dir/renderer"
        # Verify the host device before attaching the interactive guest console.
        "$metal_dir/renderer" </dev/null
        if [ -n "${SOLIN_GPU_LOG:-}" ]; then
            python3 tools/metal-bridge.py serve "$metal_dir/renderer" "$metal_dir/endpoint" \
                --trace-frames 2>>"$SOLIN_GPU_LOG" &
        else
            python3 tools/metal-bridge.py serve "$metal_dir/renderer" "$metal_dir/endpoint" \
                2>"$metal_dir/renderer.log" &
        fi
        metal_pid=$!
        while [ ! -s "$metal_dir/endpoint" ]; do
            kill -0 "$metal_pid" 2>/dev/null || { echo "Metal bridge failed to start." >&2; exit 1; }
            sleep 0.05
        done
        set -- "$@" --mount "type=bind,source=$metal_dir/endpoint,target=/run/solin-metal.json,readonly"
        ;;
    ''|off) ;;
    *) echo "Use SOLIN_GPU=metal or SOLIN_GPU=off." >&2; exit 1 ;;
esac
if [ -n "${SOLIN_PEER:-}" ]; then
    case "$SOLIN_PEER" in a|b) ;; *) echo "Use SOLIN_PEER=a or b." >&2; exit 1 ;; esac
    : "${SOLIN_PEER_LINK:?Choose a shared Docker volume with SOLIN_PEER_LINK}"
    if [ -n "${SOLIN_SSH_PORT:-}${SOLIN_FILM:-}" ] || [ "${SOLIN_GPU:-off}" = metal ]; then
        echo "The guest has one network interface. Choose the peer link or the forwarded services." >&2
        exit 1
    fi
    set -- "$@" --env "SOLIN_PEER=$SOLIN_PEER" -v "$SOLIN_PEER_LINK:/link"
fi
if [ -n "${SOLIN_SSH_PORT:-}" ]; then
    set -- "$@" --publish "127.0.0.1:$SOLIN_SSH_PORT:2222" --env SOLIN_SSH_FORWARD=1
fi
vm=$(docker create --rm -it --platform linux/arm64 \
    --env "SOLIN_RESOLUTION=${SOLIN_RESOLUTION:-640x480}" \
    --env "SOLIN_CPUS=${SOLIN_CPUS:-1}" \
    --publish "127.0.0.1:${SOLIN_WEB_PORT:-}:6080" \
    --publish "127.0.0.1:${SOLIN_VNC_PORT:-}:5900" \
    -v "${SOLIN_VOLUME:-solin-data}:/data" "$@" "${SOLIN_TEST_IMAGE:-solin-vm}" gui)

show_viewer() {
    # Port mappings are assigned when docker start succeeds.
    while ! web=$(docker port "$vm" 6080/tcp 2>/dev/null) || [ -z "$web" ]; do
        docker inspect "$vm" >/dev/null 2>&1 || return 0
        sleep 0.1
    done
    raw=$(docker port "$vm" 5900/tcp) || return 0
    viewer_resize=scale
    if [ "${SOLIN_RESOLUTION:-}" = 1024x768 ]; then viewer_resize=off; fi
    url="http://$web/vnc.html?autoconnect=1&resize=$viewer_resize"
    printf '\nSolin desktop: %s\nVNC: %s\n\n' "$url" "$raw"
    [ "${SOLIN_GUI_OPEN:-1}" = 1 ] || return 0
    # Open only after the web assets and QEMU's display are both accepting connections.
    docker exec "$vm" python3 -c '
import socket, time, urllib.request
for _ in range(300):
    try:
        with urllib.request.urlopen("http://127.0.0.1:6080/vnc.html", timeout=1), \
             socket.create_connection(("127.0.0.1", 5900), timeout=1) as vnc:
            if vnc.makefile("rb").readline() == b"RFB 003.008\n":
                break
    except OSError:
        pass
    time.sleep(0.1)
else:
    raise SystemExit(1)
' 2>/dev/null || return 0
    case $(uname -s) in
        Darwin) open "$url" </dev/null >/dev/null 2>&1 || : ;;
        Linux) if command -v xdg-open >/dev/null; then
                   xdg-open "$url" </dev/null >/dev/null 2>&1 || :
               fi ;;
    esac
}

show_viewer &
helper=$!
docker start -ai "$vm"
wait "$helper" || :
