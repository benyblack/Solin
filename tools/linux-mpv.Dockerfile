FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS build-base
RUN apk add --no-cache build-base pkgconf

FROM build-base AS ffmpeg
RUN apk add --no-cache zlib-dev
ADD --checksum=sha256:f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe https://ffmpeg.org/releases/ffmpeg-7.1.3.tar.xz /ffmpeg.tar.xz
WORKDIR /ffmpeg
RUN tar -xf /ffmpeg.tar.xz --strip-components=1
COPY tools/ffmpeg-solin-video.c /ffmpeg/libavcodec/solin_video.c
COPY include/mpv_video_abi.h /ffmpeg/libavcodec/solin_video_abi.h
RUN sed -i '/^extern const FFCodec ff_hevc_decoder;/a\extern const FFCodec ff_hevc_solin_decoder;' libavcodec/allcodecs.c && \
    printf '\nOBJS-$(CONFIG_HEVC_SOLIN_DECODER) += solin_video.o\n' >> libavcodec/Makefile && \
    sed -i '/^png_decoder_deps=/a\hevc_solin_decoder_deps="zlib"' configure
# Match Solin's film decoder and omit the FFT tables above 131072 samples.
RUN sed -i -E '/SR_TABLE\((262144|524288|1048576|2097152)\)/d; \
    /DECL_SR_CODELET\((262144|524288|1048576|2097152),/d; \
    /ff_tx_fft(262144|524288|1048576|2097152)_ns_def/d' libavutil/tx_template.c
RUN ./configure --prefix=/usr/local --disable-all --disable-autodetect \
        --enable-shared --disable-static --disable-doc --disable-debug --enable-small \
        --enable-avcodec --enable-avfilter --enable-avformat --enable-avutil \
        --enable-swscale --enable-swresample --enable-zlib \
        --enable-demuxer=mov,matroska,mpegps,mpegts,ogg,wav,mp3,flac,avi,webvtt,srt,ass \
        --enable-decoder=h264,hevc,hevc_solin,vp8,vp9,mpeg1video,mpeg2video,mpeg4,aac,mp2,mp3,ac3,eac3,dca,truehd,opus,vorbis,flac,pcm_s16le,pcm_s24le,pcm_f32le,ass,subrip,webvtt,movtext \
        --enable-parser=h264,hevc,vp8,vp9,mpegvideo,mpeg4video,aac,mpegaudio,ac3,dca,mlp,opus,vorbis,flac \
        --enable-filter=format,aformat,aresample,scale,transpose,hflip,vflip,atempo,yadif \
        --enable-protocol=file,pipe --disable-network && \
    make -j"$(getconf _NPROCESSORS_ONLN)" && make install

FROM build-base AS packages
RUN apk add --no-cache meson py3-jinja2 vulkan-headers libass-dev libx11-dev libxext-dev \
    libxpresent-dev libxrandr-dev libxscrnsaver-dev lua5.2-dev font-dejavu
ADD --checksum=sha256:2f1e624e09d72a8c9db70f910f7560e764a1c126dae42acc5b3bcef836a7aec6 https://codeload.github.com/haasn/libplacebo/tar.gz/refs/tags/v6.338.2 /libplacebo.tar.gz
WORKDIR /libplacebo
RUN tar -xf /libplacebo.tar.gz --strip-components=1 && \
    meson setup build --prefix=/usr/local --buildtype=release --auto-features=disabled -Ddemos=false && \
    meson install -C build
COPY --from=ffmpeg /usr/local/ /usr/local/
ADD --checksum=sha256:10a0f4654f62140a6dd4d380dcf0bbdbdcf6e697556863dc499c296182f081a3 https://codeload.github.com/mpv-player/mpv/tar.gz/refs/tags/v0.40.0 /mpv.tar.gz
WORKDIR /mpv
COPY tools/mpv-ao-solin.c /mpv/audio/out/ao_solin.c
COPY tools/mpv-stream-sftp.c /mpv/stream/stream_solin_sftp.c
COPY include/mpv_sftp_abi.h /mpv/solin_mpv_sftp_abi.h
COPY include/audio_abi.h /mpv/solin_audio_abi.h
RUN tar -xf /mpv.tar.gz --strip-components=1 && \
    sed -i '/^        .correct_pts = true,/a\        .video_decoders = "hevc_solin",' filters/f_decoder_wrapper.c && \
    sed -i "/'stream\/stream_file.c',/a\    'stream/stream_solin_sftp.c'," meson.build && \
    sed -i '/^extern const stream_info_t stream_info_file;/a\extern const stream_info_t stream_info_solin_sftp;' stream/stream.c && \
    sed -i '/^    &stream_info_file,/i\    \&stream_info_solin_sftp,' stream/stream.c && \
    sed -i "/'audio\/out\/ao_null.c',/a\    'audio/out/ao_solin.c'," meson.build && \
    sed -i 's/Drop files or URLs to play here\./Select a clip in Files and choose Open With > mpv./' player/lua/osc.lua && \
    sed -i '/^extern const struct ao_driver audio_out_null;/a\extern const struct ao_driver audio_out_solin;' audio/out/ao.c && \
    sed -i '/^    &audio_out_null,/i\    \&audio_out_solin,' audio/out/ao.c && \
    mkdir -p /usr/lib/mpv && ln -s /lib/ld-musl-aarch64.so.1 /usr/lib/mpv/ld-musl-aarch64.so.1 && \
    meson setup build --prefix=/usr/local --sysconfdir=/etc --buildtype=release --strip \
        --auto-features=disabled -Dgl=disabled -Dx11=enabled -Dlua=lua5.2 -Dlibmpv=false \
        '-Dc_link_args=-Wl,-rpath,/usr/lib/mpv -Wl,--dynamic-linker=/usr/lib/mpv/ld-musl-aarch64.so.1' && \
    meson install -C build
COPY tools/mpv.conf /mpv.conf
COPY tools/export-linux-apps.sh /usr/local/bin/export-linux-apps
RUN sh /usr/local/bin/export-linux-apps mpv && \
    extras=/export/extras/mpv && \
    install -D -m 644 /usr/share/fonts/dejavu/DejaVuSans.ttf "$extras/etc/mpv/subfont.ttf" && \
    install -m 644 /mpv.conf "$extras/etc/mpv/mpv.conf" && \
    printf "1\n" > "$extras/etc/mpv/solin-sftp" && \
    cd /export && find extras -type f | sort | xargs sha256sum >>SHA256SUMS

FROM scratch
COPY --from=packages /export/ /
