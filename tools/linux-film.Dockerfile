FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS build
RUN apk add --no-cache build-base
ADD --checksum=sha256:f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe https://ffmpeg.org/releases/ffmpeg-7.1.3.tar.xz /ffmpeg-7.1.3.tar.xz
RUN mkdir /ffmpeg && tar -xf /ffmpeg-7.1.3.tar.xz -C /ffmpeg --strip-components=1
WORKDIR /ffmpeg
# AAC uses transforms far smaller than 131072 samples. Omit the larger
# generic FFT tables so the static executable fits Solin's ELF load window.
RUN sed -i -E '/SR_TABLE\((262144|524288|1048576|2097152)\)/d; \
    /DECL_SR_CODELET\((262144|524288|1048576|2097152),/d; \
    /ff_tx_fft(262144|524288|1048576|2097152)_ns_def/d' libavutil/tx_template.c
RUN ./configure --disable-all --disable-autodetect --enable-avutil --enable-avcodec \
        --enable-avformat --enable-swscale --enable-swresample --enable-decoder=h264,aac \
        --enable-demuxer=mov --enable-protocol=file --disable-network --disable-pthreads \
        --disable-doc --disable-debug --enable-small --enable-pic && \
    make -j"$(getconf _NPROCESSORS_ONLN)"
COPY tools/film-decode.c tools/linux-film.Dockerfile /src/tools/
COPY include/film_abi.h /src/include/
RUN cc -std=c11 -O2 -Wall -Wextra -Werror -I. -I/src/include -static \
        -Wl,--build-id=none,-z,max-page-size=4096 -o /film-decode /src/tools/film-decode.c \
        libavformat/libavformat.a libavcodec/libavcodec.a libswscale/libswscale.a \
        libswresample/libswresample.a libavutil/libavutil.a -lm && \
    strip /film-decode && cp /ffmpeg-7.1.3.tar.xz /src/ && \
    cp COPYING.LGPLv2.1 /src/ && tar -czf /film-decode-source.tar.gz -C /src .

FROM scratch
COPY --from=build /film-decode /film-decode
COPY --from=build /film-decode-source.tar.gz /film-decode-source.tar.gz
