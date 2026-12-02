FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends gcc binutils && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY kernel/ ./
RUN gcc -std=c11 -Os -Wall -Wextra -Werror -ffreestanding -fno-builtin \
        -fno-pie -fno-stack-protector -mgeneral-regs-only -mcpu=cortex-a53 \
        -nostdlib -static -no-pie -Wl,--build-id=none,-z,max-page-size=4096,-T,link.ld \
        start.S kernel.c block.c store.c memory.c shell.c -o /solin.elf

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends qemu-system-arm && rm -rf /var/lib/apt/lists/*
RUN mkdir -p /data && truncate -s 8192 /data/solin.img
COPY --from=build /solin.elf /solin.elf
ENTRYPOINT ["qemu-system-aarch64", "-machine", "virt,gic-version=2", "-cpu", "cortex-a53", "-smp", "1", "-m", "128M", "-nodefaults", "-display", "none", "-serial", "stdio", "-monitor", "none", "-nic", "none", "-global", "virtio-mmio.force-legacy=false", "-drive", "if=none,id=storage,file=/data/solin.img,format=raw,cache=writethrough", "-device", "virtio-blk-device,drive=storage", "-kernel", "/solin.elf"]
