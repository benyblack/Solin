/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <zlib.h>

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>

#include "mpv_video_abi.h"

struct video_decoder {
    AVCodecContext *codec;
    AVPacket *packet;
    AVFrame *hardware, *download;
    struct SwsContext *scaler;
    void *pixels;
    void *compressed;
    int pixel_bytes;
    uLong compressed_capacity;
    int max_width;
};

static enum AVPixelFormat hardware_format(AVCodecContext *ctx, const enum AVPixelFormat *formats)
{
    (void)ctx;
    for (; *formats != AV_PIX_FMT_NONE; ++formats)
        if (*formats == AV_PIX_FMT_VIDEOTOOLBOX)
            return *formats;
    return AV_PIX_FMT_NONE;
}

static bool read_bytes(void *memory, size_t count)
{
    return fread(memory, 1, count, stdin) == count;
}

static bool write_bytes(const void *memory, size_t count)
{
    return fwrite(memory, 1, count, stdout) == count;
}

static bool write_reply(const struct solin_video_reply *reply, const void *pixels)
{
    return write_bytes(reply, sizeof(*reply)) &&
           (!reply->size || write_bytes(pixels, reply->size)) && fflush(stdout) == 0;
}

static int open_video(struct video_decoder *video, const struct solin_video_open *hello)
{
    if (hello->magic != SOLIN_VIDEO_MAGIC || !hello->width || hello->width > 8192 ||
        !hello->height || hello->height > 4320 || !hello->header_size ||
        hello->header_size > SOLIN_VIDEO_MAX_HEADER || hello->time_base_num <= 0 ||
        hello->time_base_den <= 0)
        return AVERROR_INVALIDDATA;

    const AVCodec *codec = avcodec_find_decoder_by_name("hevc");
    if (!codec)
        return AVERROR_DECODER_NOT_FOUND;
    video->codec = avcodec_alloc_context3(codec);
    video->packet = av_packet_alloc();
    video->hardware = av_frame_alloc();
    video->download = av_frame_alloc();
    if (!video->codec || !video->packet || !video->hardware || !video->download)
        return AVERROR(ENOMEM);

    AVCodecContext *ctx = video->codec;
    ctx->width = hello->width;
    ctx->height = hello->height;
    ctx->pkt_timebase = (AVRational){hello->time_base_num, hello->time_base_den};
    ctx->thread_count = 1;
    ctx->extradata_size = hello->header_size;
    ctx->extradata = av_mallocz(hello->header_size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!ctx->extradata)
        return AVERROR(ENOMEM);
    if (!read_bytes(ctx->extradata, hello->header_size))
        return AVERROR(EIO);
    int result = av_hwdevice_ctx_create(&ctx->hw_device_ctx, AV_HWDEVICE_TYPE_VIDEOTOOLBOX,
                                       NULL, NULL, 0);
    if (result < 0)
        return result;
    ctx->get_format = hardware_format;
    return avcodec_open2(ctx, codec, NULL);
}

static int scale_frame(struct video_decoder *video, struct solin_video_reply *reply)
{
    AVFrame *hardware = video->hardware;
    AVFrame *source = video->download;
    if (hardware->format != AV_PIX_FMT_VIDEOTOOLBOX)
        return AVERROR(ENOSYS);
    int result = av_hwframe_transfer_data(source, hardware, 0);
    if (result < 0)
        return result;
    const AVPixFmtDescriptor *description = av_pix_fmt_desc_get(source->format);
    if (!description || source->width <= 0 || source->height <= 0)
        return AVERROR_INVALIDDATA;
    bool high_depth = description->comp[0].depth > 8;
    enum AVPixelFormat output = high_depth ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;

    AVRational sar = hardware->sample_aspect_ratio;
    if (sar.num <= 0 || sar.den <= 0)
        sar = (AVRational){1, 1};
    AVRational aspect = av_mul_q(sar, (AVRational){source->width, source->height});
    if (aspect.num <= 0 || aspect.den <= 0)
        return AVERROR_INVALIDDATA;
    int width = FFMIN(source->width, video->max_width);
    int64_t height = av_rescale(width, aspect.den, aspect.num);
    int max_height = video->max_width * 3 / 4;
    if (height > max_height) {
        height = max_height;
        width = (int)av_rescale(height, aspect.num, aspect.den);
    }
    width &= ~1;
    height &= ~1;
    if (!width || !height)
        return AVERROR_INVALIDDATA;

    int size = av_image_get_buffer_size(output, width, height, 1);
    if (size <= 0)
        return AVERROR_INVALIDDATA;
    if (video->pixel_bytes != size) {
        if (av_reallocp(&video->pixels, size + AV_INPUT_BUFFER_PADDING_SIZE) < 0)
            return AVERROR(ENOMEM);
        video->compressed_capacity = compressBound(size);
        if (av_reallocp(&video->compressed, video->compressed_capacity) < 0)
            return AVERROR(ENOMEM);
        video->pixel_bytes = size;
    }
    uint8_t *planes[4];
    int strides[4];
    result = av_image_fill_arrays(planes, strides, video->pixels, output, width, height, 1);
    if (result < 0)
        return result;
    video->scaler = sws_getCachedContext(video->scaler, source->width, source->height,
                                        source->format, width, height, output,
                                        SWS_FAST_BILINEAR, NULL, NULL, NULL);
    if (!video->scaler)
        return AVERROR(ENOMEM);
    const int *coefficients = sws_getCoefficients(SWS_CS_DEFAULT);
    int full_range = hardware->color_range == AVCOL_RANGE_JPEG;
    sws_setColorspaceDetails(video->scaler, coefficients, full_range, coefficients, full_range,
                             0, 1 << 16, 1 << 16);
    result = sws_scale(video->scaler, (const uint8_t *const *)source->data, source->linesize,
                       0, source->height, planes, strides);
    if (result != height)
        return AVERROR(EIO);

    reply->sar_num = reply->sar_den = 1;
    reply->result = SOLIN_VIDEO_FRAME;
    reply->width = width;
    reply->height = height;
    reply->depth = high_depth ? 10 : 8;
    reply->size = size;
    uLongf compressed_bytes = video->compressed_capacity;
    if (compress2(video->compressed, &compressed_bytes, video->pixels, size, Z_BEST_SPEED) == Z_OK &&
        compressed_bytes < (unsigned)size * 9 / 10) {
        reply->encoding = SOLIN_VIDEO_ZLIB;
        reply->size = compressed_bytes;
    }
    reply->pts = hardware->best_effort_timestamp;
    reply->duration = hardware->duration;
    reply->range = hardware->color_range;
    reply->matrix = hardware->colorspace;
    reply->primaries = hardware->color_primaries;
    reply->transfer = hardware->color_trc;
    reply->chroma = hardware->chroma_location;
    return 0;
}

static int handle_request(struct video_decoder *video, const struct solin_video_request *request,
                          struct solin_video_reply *reply)
{
    int result = 0;
    if (request->reserved || request->size > SOLIN_VIDEO_MAX_PACKET ||
        (request->operation == SOLIN_VIDEO_PACKET ? !request->size : request->size))
        return AVERROR_INVALIDDATA;
    switch (request->operation) {
    case SOLIN_VIDEO_PACKET:
        result = av_new_packet(video->packet, request->size);
        if (result < 0)
            return result;
        if (!read_bytes(video->packet->data, request->size))
            return AVERROR(EIO);
        video->packet->pts = request->pts;
        video->packet->dts = request->dts;
        video->packet->duration = request->duration;
        video->packet->flags = request->keyframe ? AV_PKT_FLAG_KEY : 0;
        result = avcodec_send_packet(video->codec, video->packet);
        av_packet_unref(video->packet);
        break;
    case SOLIN_VIDEO_DRAIN:
        result = avcodec_send_packet(video->codec, NULL);
        break;
    case SOLIN_VIDEO_PULL:
        break;
    case SOLIN_VIDEO_FLUSH:
        avcodec_flush_buffers(video->codec);
        return 0;
    default:
        return AVERROR_INVALIDDATA;
    }
    if (result < 0 && result != AVERROR(EAGAIN) && result != AVERROR_EOF)
        return result;
    reply->consumed = result != AVERROR(EAGAIN);

    result = avcodec_receive_frame(video->codec, video->hardware);
    if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
        reply->result = result == AVERROR_EOF ? SOLIN_VIDEO_EOF : SOLIN_VIDEO_AGAIN;
        return 0;
    }
    if (result >= 0)
        result = scale_frame(video, reply);
    av_frame_unref(video->download);
    av_frame_unref(video->hardware);
    return result;
}

int main(int argc, char **argv)
{
    struct video_decoder video = {.max_width = 480};
    if (argc == 2 && !strcmp(argv[1], "640"))
        video.max_width = 640;
    else if (argc != 1 && (argc != 2 || strcmp(argv[1], "480")))
        return 1;
    struct solin_video_open hello;
    if (!read_bytes(&hello, sizeof(hello)))
        return 1;
    int result = open_video(&video, &hello);
    int32_t status = result < 0 ? SOLIN_VIDEO_ERROR : 0;
    if (write_bytes(&status, sizeof(status)) && fflush(stdout) == 0 && result >= 0) {
        struct solin_video_request request;
        while (read_bytes(&request, sizeof(request))) {
            struct solin_video_reply reply = {0};
            result = handle_request(&video, &request, &reply);
            if (result < 0)
                reply = (struct solin_video_reply){.result = SOLIN_VIDEO_ERROR};
            const void *payload = reply.encoding == SOLIN_VIDEO_ZLIB ? video.compressed : video.pixels;
            if (!write_reply(&reply, payload) || result < 0)
                break;
        }
    }
    if (result < 0)
        fprintf(stderr, "Solin VideoToolbox: %s\n", av_err2str(result));
    av_free(video.pixels);
    av_free(video.compressed);
    sws_freeContext(video.scaler);
    av_frame_free(&video.download);
    av_frame_free(&video.hardware);
    av_packet_free(&video.packet);
    avcodec_free_context(&video.codec);
    return result < 0;
}
