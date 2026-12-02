FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS fixtures
RUN apk add --no-cache gcc musl-dev
COPY linux_large_files.c /tmp/source.c
RUN mkdir -p /out /work && cd /work && \
    gcc -static -s -Os -Wall -Wextra -Werror /tmp/source.c -o /out/large-linux && \
    /out/large-linux write && /out/large-linux read
FROM scratch
COPY --from=fixtures /out/ /
