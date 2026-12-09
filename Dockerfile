ARG SOLIN_RAM_MIB=1536
FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends gcc binutils libc6-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY include/ /include/
ENV CFLAGS="-std=c11 -Os -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-pie -fno-stack-protector -mgeneral-regs-only -mcpu=cortex-a53 -I/include"
ENV LDFLAGS="-nostdlib -static -no-pie -Wl,--build-id=none,-z,max-page-size=4096"

FROM build AS kernel
ARG SOLIN_RAM_MIB
COPY kernel/ kernel/
COPY boot/ boot/
# The loader publishes filesystem checkpoints before enabling the MMU. Its
# memory accesses must respect the alignment of the on-disk fields.
# HVF can emulate MMIO loads and stores that have an instruction syndrome.
RUN gcc $CFLAGS -fno-auto-inc-dec -DSOLIN_RAM_MIB=$SOLIN_RAM_MIB -Ikernel -Iboot $LDFLAGS -Wl,-T,kernel/link.ld $(cat kernel/units) -o /solin.elf && \
    gcc $CFLAGS -fno-auto-inc-dec -mstrict-align -ffunction-sections -fdata-sections -Ikernel -Iboot $LDFLAGS -Wl,--gc-sections,-T,boot/link.ld boot/start.S boot/loader.c boot/kernel_image.c boot/slots.c boot/watchdog.c kernel/block.c kernel/store.c kernel/memory.c kernel/arch.S -o /boot.elf

FROM build AS user
RUN apt-get update && apt-get install -y --no-install-recommends musl-dev && rm -rf /var/lib/apt/lists/*
ARG SOLIN_RAM_MIB
COPY kernel/memory.c /src/memory.c
COPY user/ ./
RUN gcc -E -P -I/include -x assembler-with-cpp link.ld.S -o link.ld && \
    mkdir /programs && \
    for name in hello ls spin ed cc init sh grep wc core ld as netstat ether ifconfig ping udp-echo udp-send tcp-echo tcp-send httpd greet-web fetch netup dhcp lookup health; do \
        gcc $CFLAGS $LDFLAGS -Wl,-T,link.ld start.S "$name.c" -o "/programs/$name.elf" || exit 1; \
    done && \
    gcc $CFLAGS $LDFLAGS -Wl,-T,link.ld start.S guest/cat.c guest/stream.c -o /programs/cat.elf && \
    for name in desktop editor terminal xserver triangle checker breakout elfld build-kernel build-userland pkg pkg-sign svc svcd; do \
        gcc $CFLAGS -DSOLIN_RAM_MIB=$SOLIN_RAM_MIB $LDFLAGS -Wl,-T,link.ld start.S "$name.c" memory.c -o "/programs/$name.elf" || exit 1; \
    done && \
    gcc $(echo "$CFLAGS" | sed 's/-mgeneral-regs-only//') -O2 $LDFLAGS -Wl,-T,link.ld start.S movie.c memory.c -o /programs/movie.elf && \
    sh build-kcc.sh && \
    cp cc.c ld.c cc_*.h /programs/ && cp -r guest /programs/src && \
    mkdir -p /programs/user && \
    cp start.S api.h stream.h window.h desktop.c editor.c editor_*.h native_font*.h terminal.c terminal_graphics.h xserver.c xserver_*.h desktop_*.h movie.c movie_*.h triangle.c checker.c breakout.c graphics.h film_decoder.h audio.h init.c sh.c core.c ed.c grep.c wc.c ls.c hello.c greet.c greet-file.c greet-web.c greet.manifest greet-web.svc greet-web.manifest greet-web.txt spin.c netstat.c ether.c ifconfig.c ping.c udp-echo.c udp-send.c tcp-echo.c tcp-send.c httpd.c fetch.c lookup.c netup.c dhcp.c pkg.c pkg-sign.c pkg-*.h svc.c svcd.c svc-*.h service*.h health.c http-client.h net-config.h dns.h tcp-tools.h http-tools.h http-server.h socket-tools.h udp-tools.h ipv4_text.h userland.units /programs/user/ && \
    cp -r guest /programs/user/

# Ship the corresponding compiler sources and the same user-stage build recipe.
FROM build AS compiler-source
COPY Dockerfile ./
COPY user/ user/
COPY include/ include/
COPY kernel/memory.c kernel/memory.c
COPY tools/make-native-font.py tools/native-font-license.txt tools/
RUN tar czf /solin-compiler-source.tar.gz Dockerfile user include kernel tools

FROM build AS disktool
COPY kernel/ /src/kernel/
COPY tools/disktool.c ./
COPY boot/ boot/
RUN gcc -std=gnu11 -O2 -Wall -Wextra -Werror -DSOLIN_IMAGE_TOOL -Ikernel -I/include -Iboot \
        disktool.c kernel/store.c kernel/program.c boot/kernel_image.c boot/slots.c -o /usr/local/bin/disktool

FROM disktool AS image
COPY --chmod=755 tools/seed.sh /usr/local/bin/solin-seed
COPY rootfs/etc/solin/apps/*.app tools/app-entries/*.app /usr/share/solin/app-entries/
COPY tools/mpv.conf /usr/share/solin/mpv.conf
COPY rootfs/movies/demo.mpg /usr/share/solin/demo.mpg
COPY tools/stock-v*.sha256 /usr/share/solin/
COPY --from=user /programs/ /usr/share/solin/
COPY tools/native-font-license.txt /usr/share/solin/user/native-font-license.txt
COPY --from=kernel /solin.elf /solin.elf
COPY kernel/ /usr/share/solin/kernel/
COPY boot/ /usr/share/solin/boot/
COPY sdk/ include/ /usr/share/solin/include/
COPY user/api.h user/window.h user/stream.h /usr/share/solin/include/
RUN disktool create /solin.img && solin-seed /solin.img && disktool boot-seed /solin.img /solin.elf

# Keep QEMU's RFB protocol and input handling. Wake its VNC encoder when
# VirtIO-GPU publishes damage instead of waiting for the stock 30 ms refresh.
FROM debian:trixie-slim AS gui-qemu
RUN sed -i 's/^Types: deb$/Types: deb deb-src/' /etc/apt/sources.list.d/debian.sources && \
    apt-get update && apt-get install -y --no-install-recommends \
        build-essential dpkg-dev meson pkg-config python3-venv ca-certificates \
        libfdt-dev libglib2.0-dev libjpeg62-turbo-dev libpixman-1-dev libpng-dev libslirp-dev zlib1g-dev && \
    apt-get source qemu
RUN mkdir /build && mv /qemu-*/ /src
WORKDIR /build
RUN /src/configure --target-list=aarch64-softmmu --without-default-features --disable-download --disable-install-blobs \
    --enable-vnc --enable-vnc-jpeg --enable-png --enable-pixman --enable-slirp --enable-kvm \
    --enable-fdt=system --prefix=/usr --datadir=/usr/share
COPY tools/qemu-vnc-refresh.patch /build/vnc.patch
RUN patch --directory=/src --strip=1 < /build/vnc.patch && ninja -j 12 qemu-system-aarch64 && strip qemu-system-aarch64

FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS gtk-support
# GIO reads the text MIME database when it cannot map mime.cache.
RUN apk add --no-cache galculator=2.1.4-r4 librsvg=2.60.0-r0 && \
    pixbuf=/usr/lib/gdk-pixbuf-2.0/2.10.0 && \
    svg="$pixbuf/loaders/libpixbufloader_svg.so" && \
    mkdir -p /support/usr/share/mime /support/usr/share/icons/hicolor/48x48/apps \
        "/support$pixbuf/loaders" /support/lib && \
    cp /usr/share/mime/aliases /usr/share/mime/globs2 /usr/share/mime/magic \
       /usr/share/mime/subclasses /support/usr/share/mime/ && \
    cp /usr/share/icons/hicolor/index.theme /support/usr/share/icons/hicolor/ && \
    cp /usr/share/icons/hicolor/48x48/apps/galculator.png /support/usr/share/icons/hicolor/48x48/apps/ && \
    cp "$svg" "/support$svg" && \
    gdk-pixbuf-query-loaders "$svg" > "/support$pixbuf/loaders.cache" && \
    grep -q '^"svg"' "/support$pixbuf/loaders.cache" && \
    ldd /usr/bin/galculator > /tmp/galculator.ldd && ldd "$svg" > /tmp/svg.ldd && \
    for app in galculator svg; do \
        awk '$2 == "=>" && $3 ~ /^\// {print $3}' "/tmp/$app.ldd" | sort -u > "/tmp/$app.libs"; \
    done && \
    comm -13 /tmp/galculator.libs /tmp/svg.libs > /tmp/svg-extra.libs && \
    while IFS= read -r lib; do cp -L "$lib" /support/lib/ || exit 1; done < /tmp/svg-extra.libs

FROM gtk-support AS galculator-build
RUN apk add --no-cache build-base gtk+3.0-dev flex bison intltool automake
ADD --checksum=sha256:01cfafe6606e7ec45facb708ef85efd6c1e8bb41001a999d28212a825ef778ae \
    https://distfiles.alpinelinux.org/distfiles/v3.22/galculator-2.1.4.tar.bz2 /src/galculator-2.1.4.tar.bz2
COPY tools/galculator-preferences.patch /src/galculator-preferences.patch
WORKDIR /src
RUN tar -xf galculator-2.1.4.tar.bz2 && cd galculator-2.1.4 && \
    patch -p1 < ../galculator-preferences.patch && \
    cp /usr/share/automake-*/config.guess /usr/share/automake-*/config.sub . && \
    ./configure --prefix=/usr CFLAGS='-Os -fcommon' && \
    make -C src -j 4 && strip src/galculator

FROM debian:trixie-slim
ARG SOLIN_RAM_MIB
RUN apt-get update && apt-get install -y --no-install-recommends qemu-system-arm novnc python3-aiohttp openssh-client && rm -rf /var/lib/apt/lists/*
COPY --from=gui-qemu /build/qemu-system-aarch64 /usr/bin/solin-qemu-gui
COPY --from=compiler-source /solin-compiler-source.tar.gz /usr/share/doc/solin/solin-compiler-source.tar.gz
COPY --from=user /usr/share/doc/musl/copyright /usr/share/doc/solin/musl-copyright
COPY user/tinycc/COPYING /usr/share/doc/solin/TinyCC-COPYING
COPY --from=image /usr/local/bin/ /usr/local/bin/
COPY --from=image /solin.img /data/solin.img
COPY --from=image /usr/share/solin/ /usr/share/solin/
COPY --from=gtk-support /support/ /usr/share/solin/gtk-support/
COPY --from=galculator-build /src/galculator-2.1.4/src/galculator /usr/share/solin/galculator.elf
COPY --from=galculator-build /src/galculator-2.1.4.tar.bz2 /src/galculator-preferences.patch /usr/share/doc/solin/
COPY --from=kernel /solin.elf /solin.elf
COPY --from=kernel /boot.elf /boot.elf
RUN echo "$SOLIN_RAM_MIB" > /usr/share/solin/ram-mib
COPY tools/gui_server.py /usr/local/bin/solin-gui-server
COPY tools/gui_audio.js /usr/local/share/solin/gui_audio.js
COPY tools/gui_frame_queue.js /usr/share/novnc/core/solin-frame-queue.js
RUN --mount=from=gui-qemu,source=/usr/bin/patch,target=/tmp/patch \
    --mount=source=tools/novnc-frame-queue.patch,target=/tmp/novnc-frame-queue.patch \
    /tmp/patch --directory=/usr/share/novnc --strip=1 < /tmp/novnc-frame-queue.patch
COPY tools/film-range.py /usr/local/bin/solin-film-range
COPY tools/gpu-mailbox.py /usr/local/bin/solin-gpu-mailbox
COPY tools/metal-bridge.py /usr/local/bin/solin-metal-bridge
COPY tools/factory-kernels.sha256 /usr/share/solin/
COPY --chmod=755 tools/configure-ssh.sh /usr/local/bin/solin-configure-ssh
COPY --chmod=755 tools/launch.sh /usr/local/bin/solin
ENTRYPOINT ["flock", "--nonblock", "--no-fork", "/data/.solin.lock", "/usr/local/bin/solin"]
