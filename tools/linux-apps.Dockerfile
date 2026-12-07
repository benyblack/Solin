FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS alpine
COPY export-linux-apps.sh /usr/local/bin/export-linux-apps

FROM alpine AS dev-packages
RUN apk add --no-cache dash=0.5.12-r3 make=4.4.1-r3 git=2.49.1-r0 && \
    sh /usr/local/bin/export-linux-apps dash busybox make git && \
    mkdir -p /export/usr/share/git-core && cp -R /usr/share/git-core/templates /export/usr/share/git-core/ && \
    cd /export && find usr -type f | sort | xargs sha256sum >>SHA256SUMS && \
    apk info -v | grep -E '^(dash|busybox|make|git)-[0-9]' >VERSIONS

FROM scratch AS dev-apps
COPY --from=dev-packages /export/ /

FROM alpine AS runtime-packages
RUN apk add --no-cache nginx=1.28.3-r11 python3=3.12.16-r0 git=2.49.1-r0 curl=8.14.1-r4 \
    sqlite=3.49.2-r1 dash=0.5.12-r3
COPY export-linux-runtime.sh stdlib-archive.py /tmp/
RUN sh /tmp/export-linux-runtime.sh

FROM scratch AS runtime-apps
COPY --from=runtime-packages /export/ /

FROM alpine AS ssh-packages
RUN apk add --no-cache dropbear=2025.88-r1 dash=0.5.12-r3 openssh-sftp-server=10.0_p1-r11 && \
    echo '5f4585b5c6f880dd5189d2e81d774bdb80b501f5d80270661071e7452fa628be  /usr/sbin/dropbear' | sha256sum -c - && \
    echo '91b8cd4a133cc47ece37eff8898f90499cee3cccc07d3595e3e17bd3aba2b18a  /usr/bin/dropbearkey' | sha256sum -c - && \
    echo '72660b974db0ad62c23d1ce7f193b47bcb40e2eefca257ee647414d4d966f00d  /usr/lib/ssh/sftp-server' | sha256sum -c - && \
    PATH="$PATH:/usr/lib/ssh" sh /usr/local/bin/export-linux-apps dropbear dropbearkey dash busybox sftp-server && \
    apk info -v | grep -E '^(dropbear|dash|busybox|openssh-sftp-server)-[0-9]' >/export/VERSIONS
COPY ssh-service/ /export/extras/dropbear/
RUN cd /export && find bin lib deps extras -type f | sort | xargs sha256sum >SHA256SUMS

FROM scratch AS ssh-apps
COPY --from=ssh-packages /export/ /

FROM alpine AS ssh-client-packages
COPY ssh-client.conf /tmp/ssh_config
RUN apk add --no-cache openssh-client-default=10.0_p1-r11 openssh-keygen=10.0_p1-r11 && \
    echo 'fe830f67aa3c2a1ea559e1845e730a87ad89787a3dbf4bd00f6940d721906f0f  /usr/bin/ssh' | sha256sum -c - && \
    echo '210e902c348ac2c76f790555e4e3019768a6eba7a95ce4ef7b390afd7ef4fac5  /usr/bin/ssh-keygen' | sha256sum -c - && \
    sh /usr/local/bin/export-linux-apps ssh ssh-keygen && \
    mkdir -p /export/extras/ssh/etc/ssh && \
    cp /tmp/ssh_config /export/extras/ssh/etc/ssh/ssh_config && \
    cd /export && printf '%s\n' 'root:!:0:0:root:/root:/bin/sh' >passwd && \
    find bin lib deps extras -type f | sort | xargs sha256sum >SHA256SUMS && \
    sha256sum passwd >>SHA256SUMS && \
    apk info -v | grep -E '^openssh-(client-default|keygen)-[0-9]' >VERSIONS

FROM scratch AS ssh-client-apps
COPY --from=ssh-client-packages /export/ /

FROM alpine AS packages
RUN apk add --no-cache tar=1.35-r3 sqlite=3.49.2-r1 curl=8.14.1-r4 && \
    sh /usr/local/bin/export-linux-apps tar sqlite3 curl && \
    { tar --version | head -1; sqlite3 --version; curl --version; } >/export/VERSIONS

FROM scratch
COPY --from=packages /export/ /
