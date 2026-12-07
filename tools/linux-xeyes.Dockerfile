FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS packages
COPY export-linux-apps.sh /usr/local/bin/export-linux-apps
RUN apk add --no-cache xeyes=1.3.0-r0 && \
    echo 'a54a0cb7b1ec12c27e8c716f02aafa22d10f96e9e0fc59703dbd2c1bcc6d0976  /usr/bin/xeyes' | sha256sum -c - && \
    sh /usr/local/bin/export-linux-apps xeyes && \
    apk info -v > /export/VERSIONS

FROM scratch
COPY --from=packages /export/ /
