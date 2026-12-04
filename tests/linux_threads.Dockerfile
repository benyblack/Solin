FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS fixture
RUN apk add --no-cache gcc musl-dev linux-headers
COPY linux_threads.c /tmp/source.c
RUN mkdir -p /out && gcc -Os -Wall -Wextra -Werror -pthread -static -s /tmp/source.c -o /out/threads && /out/threads
COPY linux_events.c /tmp/events.c
RUN gcc -Os -Wall -Wextra -Werror -static -s /tmp/events.c -o /out/events && /out/events
FROM scratch
COPY --from=fixture /out/ /
