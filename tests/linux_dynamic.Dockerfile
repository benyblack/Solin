# The compiler and reference programs run on ARM64 Linux. Only ELF files
# and reference output are exported, independently of Solin's toolchain.
FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS stock
FROM stock AS compiler
RUN apk add --no-cache gcc musl-dev
WORKDIR /work
COPY linux_greet.c linux_greet_library.c ./
RUN for v in 1 2; do \
        gcc -shared -fPIC -Wl,-soname,libgreet.so -DVERSION="\"$v\"" \
            -o libgreet$v.so linux_greet_library.c || exit 1; \
    done && ln -s libgreet1.so libgreet.so && gcc linux_greet.c -L. -lgreet -o dhello

FROM stock AS reference
COPY --from=compiler /work/dhello /work/libgreet1.so /work/libgreet2.so /out/
RUN set -eu; cd /out; \
    cp /bin/busybox .; cp -L /lib/ld-musl-aarch64.so.1 .; \
    for v in 1 2; do \
        cp libgreet$v.so /lib/libgreet.so; status=0; \
        ./dhello >greet$v.out || status=$?; test "$status" -eq 7; \
    done; \
    mkdir /samples; awk 'BEGIN { for (i=0;i<1500;i++) print "Solin " i }' >/samples/input; \
    cp /samples/input input; busybox ls -1 --color=never /samples >ls.out; \
    busybox sh -c '/bin/busybox cat /samples/input | /bin/busybox wc -c' >count.out
FROM scratch
COPY --from=reference /out/ /
