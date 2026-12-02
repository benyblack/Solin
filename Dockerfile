ARG SOLIN_RAM_MIB=128
FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends gcc binutils libc6-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY include/ /include/
ENV CFLAGS="-std=c11 -Os -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-pie -fno-stack-protector -mgeneral-regs-only -mcpu=cortex-a53 -I/include"
ENV LDFLAGS="-nostdlib -static -no-pie -Wl,--build-id=none,-z,max-page-size=4096,-T,link.ld"

FROM build AS kernel
ARG SOLIN_RAM_MIB
COPY kernel/ ./
RUN gcc $CFLAGS -DSOLIN_RAM_MIB=$SOLIN_RAM_MIB $LDFLAGS start.S user_entry.S kernel.c user.c program.c block.c store.c memory.c shell.c -o /solin.elf

FROM build AS user
COPY user/ ./
RUN gcc -E -P -I/include -x c link.ld.S -o link.ld && \
    gcc $CFLAGS $LDFLAGS start.S hello.c -o /hello.elf

FROM build AS image
COPY kernel/ /src/kernel/
COPY tools/disktool.c ./
COPY --from=user /hello.elf /hello.elf
RUN gcc -std=gnu11 -O2 -Wall -Wextra -Werror -DSOLIN_IMAGE_TOOL -Ikernel -I/include \
        disktool.c kernel/store.c kernel/program.c -o /disktool && \
    truncate -s 8192 /solin.img && /disktool upgrade /solin.img hello /hello.elf

FROM debian:trixie-slim
ARG SOLIN_RAM_MIB
RUN apt-get update && apt-get install -y --no-install-recommends qemu-system-arm && rm -rf /var/lib/apt/lists/*
COPY --from=image /disktool /usr/local/bin/disktool
COPY --from=image /solin.img /data/solin.img
COPY --from=user /hello.elf /usr/share/solin/hello.elf
COPY --from=kernel /solin.elf /solin.elf
RUN echo "$SOLIN_RAM_MIB" > /usr/share/solin/ram-mib
COPY --chmod=755 tools/launch.sh /usr/local/bin/solin
ENTRYPOINT ["flock", "--nonblock", "--no-fork", "/data/.solin.lock", "/usr/local/bin/solin"]
