FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS fixture
RUN apk add --no-cache gcc musl-dev linux-headers
COPY linux_credentials.c /tmp/source.c
RUN gcc -Os -Wall -Wextra -Werror -static -s /tmp/source.c -o /credentials && /credentials
FROM scratch
COPY --from=fixture /credentials /
