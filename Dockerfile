ARG SOLIN_RAM_MIB=128
FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends gcc binutils libc6-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY include/ /include/
ENV CFLAGS="-std=c11 -Os -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-pie -fno-stack-protector -mgeneral-regs-only -mcpu=cortex-a53 -I/include"
ENV LDFLAGS="-nostdlib -static -no-pie -Wl,--build-id=none,-z,max-page-size=4096"

FROM build AS kernel
ARG SOLIN_RAM_MIB
COPY kernel/ ./
RUN gcc $CFLAGS -DSOLIN_RAM_MIB=$SOLIN_RAM_MIB $LDFLAGS -Wl,-T,link.ld *.S *.c -o /solin.elf

FROM build AS user
COPY user/ ./
RUN gcc -E -P -I/include -x assembler-with-cpp link.ld.S -o link.ld && \
    mkdir /programs && \
    for name in hello cat ls spin ed cc init sh grep wc core; do \
        gcc $CFLAGS $LDFLAGS -Wl,-T,link.ld start.S "$name.c" -o "/programs/$name.elf" || exit 1; \
    done && \
    gcc -E -P -I/include -x assembler-with-cpp cc_vm.ld.S -o vm.ld && \
    gcc $CFLAGS -ffunction-sections -fdata-sections $LDFLAGS -Wl,--gc-sections,-T,vm.ld start.S cc_vm.c -o /programs/ccvm.elf && \
    cp cc.c /programs/

FROM build AS disktool
COPY kernel/ /src/kernel/
COPY tools/disktool.c ./
RUN gcc -std=gnu11 -O2 -Wall -Wextra -Werror -DSOLIN_IMAGE_TOOL -Ikernel -I/include \
        disktool.c kernel/store.c kernel/program.c -o /usr/local/bin/disktool

FROM disktool AS image
COPY --chmod=755 tools/seed.sh /usr/local/bin/solin-seed
COPY --from=user /programs/ /usr/share/solin/
RUN disktool create /solin.img && solin-seed /solin.img

FROM debian:trixie-slim
ARG SOLIN_RAM_MIB
RUN apt-get update && apt-get install -y --no-install-recommends qemu-system-arm && rm -rf /var/lib/apt/lists/*
COPY --from=image /usr/local/bin/ /usr/local/bin/
COPY --from=image /solin.img /data/solin.img
COPY --from=user /programs/ /usr/share/solin/
COPY --from=kernel /solin.elf /solin.elf
RUN echo "$SOLIN_RAM_MIB" > /usr/share/solin/ram-mib
COPY --chmod=755 tools/launch.sh /usr/local/bin/solin
ENTRYPOINT ["flock", "--nonblock", "--no-fork", "/data/.solin.lock", "/usr/local/bin/solin"]
