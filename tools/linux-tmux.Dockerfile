FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS packages
COPY export-linux-apps.sh /usr/local/bin/export-linux-apps
RUN apk add --no-cache tmux=3.5a-r1 && \
    echo '5e0999beedcd627669ff6ebc09b43fb7606df2b262c7f6056ceb263d12eee862  /usr/bin/tmux' | sha256sum -c - && \
    sh /usr/local/bin/export-linux-apps tmux && \
    for terminal in s/screen s/screen-256color t/tmux t/tmux-256color x/xterm x/xterm-256color; do \
        mkdir -p "/export/extras/tmux/etc/terminfo/${terminal%/*}" && \
        cp "/etc/terminfo/$terminal" "/export/extras/tmux/etc/terminfo/$terminal" || exit 1; \
    done && \
    cd /export && find bin lib deps extras -type f | sort | xargs sha256sum >SHA256SUMS && \
    tmux -V >VERSIONS

FROM scratch
COPY --from=packages /export/ /
