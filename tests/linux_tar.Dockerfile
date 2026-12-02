FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS fixtures
RUN apk add --no-cache gcc musl-dev tar=1.35-r3
COPY linux_tar.c /tmp/source.c
RUN set -eu; mkdir -p /out /tree/tools/nested /extracted; \
    cd /tree; \
    gcc -static -s -Os -Wall -Wextra -Werror -DGREET /tmp/source.c -o tools/nested/greet; \
    gcc -static -s -Os -Wall -Wextra -Werror /tmp/source.c -o /out/check-tar; \
    chmod 0750 tools; chmod 0710 tools/nested; chmod 0751 tools/nested/greet; \
    cp tools/nested/greet tools/nested/greet-data; chmod 0644 tools/nested/greet-data; \
    printf 'Solin archive test\n' >tools/nested/note; chmod 0640 tools/nested/note; \
    ln -s nested/greet tools/greet; ln -s nested tools/alias; \
    ln -s loop-a tools/loop-b; ln -s loop-b tools/loop-a; ln -s missing tools/dangling; \
    tar --sort=name --format=pax --mtime=@1700000123.456789123 --owner=1001 --group=1002 \
        -cf /out/tools.tar tools; \
    cd /extracted; tar -xpf /out/tools.tar; \
    /out/check-tar >/out/metadata.out; \
    tools/greet >/out/greet.out; cp tools/nested/greet /out/greet
FROM scratch
COPY --from=fixtures /out/ /
