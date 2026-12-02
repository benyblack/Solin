FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends gcc binutils && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY include/ /include/
ENV CFLAGS="-std=c11 -Os -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-pie -fno-stack-protector -mgeneral-regs-only -mcpu=cortex-a53 -I/include"
ENV LDFLAGS="-nostdlib -static -no-pie -Wl,--build-id=none,-z,max-page-size=4096,-T,link.ld"

FROM build AS kernel
COPY kernel/ ./
RUN gcc $CFLAGS $LDFLAGS start.S user_entry.S kernel.c user.c block.c store.c memory.c shell.c -o /solin.elf

FROM build AS user
COPY user/ ./
RUN gcc -E -P -I/include -x c link.ld.S -o link.ld && \
    gcc $CFLAGS $LDFLAGS start.S hello.c -o /hello.elf

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends qemu-system-arm && rm -rf /var/lib/apt/lists/*
RUN mkdir -p /data && truncate -s 8192 /data/solin.img
COPY --from=user /hello.elf /hello.elf
COPY --from=kernel /solin.elf /solin.elf
ENTRYPOINT ["qemu-system-aarch64", "-machine", "virt,gic-version=2", "-cpu", "cortex-a53", "-smp", "1", "-m", "128M", "-nodefaults", "-display", "none", "-serial", "stdio", "-monitor", "none", "-nic", "none", "-global", "virtio-mmio.force-legacy=false", "-drive", "if=none,id=storage,file=/data/solin.img,format=raw,cache=writethrough", "-device", "virtio-blk-device,drive=storage", "-device", "loader,file=/hello.elf", "-kernel", "/solin.elf"]
