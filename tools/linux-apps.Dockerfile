FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS packages
RUN apk add --no-cache tar=1.35-r3 sqlite=3.49.2-r1 curl=8.14.1-r4 && \
    mkdir -p /export/bin /export/lib /export/deps && \
    for cmd in tar sqlite3 curl; do \
        exe=$(command -v "$cmd") && cp "$exe" /export/bin/ && \
        ldd "$exe" >/tmp/dependencies && \
        awk '{for (i=1; i<=NF; i++) if ($i ~ /^\//) print $i}' /tmp/dependencies | sort -u >/tmp/paths && \
        while read -r lib; do cp -L "$lib" /export/lib/ && basename "$lib"; done </tmp/paths >/export/deps/"$cmd" || exit 1; \
    done && cd /export && sha256sum bin/* lib/* >SHA256SUMS && \
    { tar --version | head -1; sqlite3 --version; curl --version; } >VERSIONS
FROM scratch
COPY --from=packages /export/ /
