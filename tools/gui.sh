#!/bin/sh
# Docker assigns unused host ports and keeps the QEMU serial console attached.
set -eu
set --
if [ -n "${SOLIN_FILM:-}" ]; then
    [ -f "$SOLIN_FILM" ] && [ -r "$SOLIN_FILM" ] || { echo "Cannot read movie: $SOLIN_FILM" >&2; exit 1; }
    film=$(realpath "$SOLIN_FILM")
    set -- --volume "$film:/input/film.mp4:ro" --env SOLIN_FILM_ATTACHED=1
fi
vm=$(docker create --rm -it --platform linux/arm64 \
    --publish "127.0.0.1:${SOLIN_WEB_PORT:-}:6080" \
    --publish "127.0.0.1:${SOLIN_VNC_PORT:-}:5900" \
    -v "${SOLIN_VOLUME:-solin-data}:/data" "$@" solin-vm gui)

show_viewer() {
    # Port mappings are assigned when docker start succeeds.
    while ! web=$(docker port "$vm" 6080/tcp 2>/dev/null) || [ -z "$web" ]; do
        docker inspect "$vm" >/dev/null 2>&1 || return 0
        sleep 0.1
    done
    raw=$(docker port "$vm" 5900/tcp) || return 0
    url="http://$web/vnc.html?autoconnect=1&resize=scale"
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
cleanup() {
    # If publishing failed, the guest never ran and Docker may leave it in Created.
    if [ "$(docker inspect -f '{{.State.Status}}' "$vm" 2>/dev/null)" = created ]; then
        docker rm "$vm" >/dev/null 2>&1 || :
    fi
}
trap cleanup EXIT
docker start -ai "$vm"
wait "$helper" || :
