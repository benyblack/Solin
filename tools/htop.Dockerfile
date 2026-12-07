# Export the original ARM64 distribution files and ncurses' xterm entries.
FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS packages
RUN apk add --no-cache htop=3.4.1-r1 && mkdir /export && \
    cp /usr/bin/htop /etc/terminfo/x/xterm /etc/terminfo/x/xterm-256color /export/ && \
    cp -L /lib/ld-musl-aarch64.so.1 /usr/lib/libncursesw.so.6 /export/ && \
    echo '5232add81fd06a2793ea473f56f9d4f91c491e86eceac3c7552b119b9c2dd216  /export/htop' | sha256sum -c -
FROM scratch
COPY --from=packages /export/ /
