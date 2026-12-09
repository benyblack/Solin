FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS packages
COPY export-linux-apps.sh /usr/local/bin/export-linux-apps
RUN apk add --no-cache galculator=2.1.4-r4 font-dejavu && \
    echo 'f7bff4805138a85c215ab54acfc3b3326d21efd0dee3dc5a2c0d49459e9d4bfa  /usr/bin/galculator' | sha256sum -c - && \
    sh /usr/local/bin/export-linux-apps galculator && \
    extras=/export/extras/galculator && \
    mkdir -p "$extras/etc/fonts" "$extras/var/cache/fontconfig" "$extras/usr/share" "$extras/.config" && \
    cp -R /usr/share/galculator "$extras/usr/share/" && \
    for font in DejaVuSans.ttf DejaVuSans-Bold.ttf DejaVuSansMono.ttf; do \
        install -D -m 644 "/usr/share/fonts/dejavu/$font" "$extras/usr/share/fonts/dejavu/$font" || exit 1; \
    done && \
    printf '%s\n' '<fontconfig>' '<dir>/usr/share/fonts</dir>' \
        '<cachedir>/var/cache/fontconfig</cachedir>' '</fontconfig>' >"$extras/etc/fonts/fonts.conf" && \
    cd /export && find extras -type f | sort | xargs sha256sum >>SHA256SUMS && apk info -v >VERSIONS

FROM scratch
COPY --from=packages /export/ /
