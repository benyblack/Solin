FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS packages
COPY export-linux-apps.sh /usr/local/bin/export-linux-apps
RUN apk add --no-cache xmessage=1.0.7-r0 xterm=399-r0 dash=0.5.12-r3 && \
    echo '012cac6398e4b6c0fb307dcf15206911a2ac5baee8e81ffec525ac8764125c2f  /usr/bin/xmessage' | sha256sum -c - && \
    echo '4a8137be8f226e5fd9e80f69d8d9ded2a38acfcd1ae1de9037e77f5dcfb53f4f  /usr/bin/xterm' | sha256sum -c - && \
    sh /usr/local/bin/export-linux-apps xmessage xterm dash busybox && \
    for file in /usr/share/X11/XErrorDB /usr/share/X11/locale/locale.dir /usr/share/X11/locale/locale.alias /usr/share/X11/locale/compose.dir /usr/share/X11/locale/C/*; do \
        install -D -m 644 "$file" "/export/extras/common$file" || exit 1; done && \
    for file in /usr/share/X11/app-defaults/Xmessage*; do \
        install -D -m 644 "$file" "/export/extras/xmessage$file" || exit 1; done && \
    for file in /usr/lib/X11/app-defaults/XTerm* /etc/terminfo/x/xterm; do \
        install -D -m 644 "$file" "/export/extras/xterm$file" || exit 1; done && \
    cd /export && find extras -type f | sort | xargs sha256sum >>SHA256SUMS && apk info -v >VERSIONS

FROM scratch
COPY --from=packages /export/ /
