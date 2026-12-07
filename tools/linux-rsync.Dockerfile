FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS packages
COPY export-linux-apps.sh /usr/local/bin/export-linux-apps
RUN apk add --no-cache rsync=3.5.2-r1 && \
    echo '87bfc4d61f23232a21c5c9033121b7eefcbd6522a978a90fceff6c1d68f104cb  /usr/bin/rsync' | sha256sum -c - && \
    sh /usr/local/bin/export-linux-apps rsync && \
    apk info -v rsync >/export/VERSIONS

FROM scratch
COPY --from=packages /export/ /
