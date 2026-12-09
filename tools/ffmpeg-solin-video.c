/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

#include "libavutil/error.h"
#include "libavutil/imgutils.h"
#include "libavutil/mem.h"
#include "avcodec.h"
#include "codec_internal.h"
#include "codec_par.h"
#include "decode.h"
#include "solin_video_abi.h"

typedef struct SolinVideoDecoder {
    int socket;
    int width, height;
    bool pending, draining, wait_keyframe, reported, waiting_for_packet;
    AVPacket *packet;
    AVCodecContext *software;
    uint8_t *wire_buffer;
    unsigned wire_capacity;
} SolinVideoDecoder;

static bool wire_io(int fd, void *memory, size_t remaining, bool send_data)
{
    char *bytes = memory;
    while (remaining) {
        ssize_t count = send_data ? send(fd, bytes, remaining, MSG_NOSIGNAL) :
                                   read(fd, bytes, remaining);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd ready = {.fd = fd, .events = send_data ? POLLOUT : POLLIN};
            if (poll(&ready, 1, 5000) > 0 && (ready.revents & ready.events))
                continue;
        }
        if (count <= 0)
            return false;
        bytes += count;
        remaining -= count;
    }
    return true;
}

static int close_decoder(AVCodecContext *ctx)
{
    SolinVideoDecoder *video = ctx->priv_data;
    if (video->socket >= 0)
        close(video->socket);
    video->socket = -1;
    avcodec_free_context(&video->software);
    av_packet_free(&video->packet);
    av_freep(&video->wire_buffer);
    return 0;
}

static int open_decoder(AVCodecContext *ctx)
{
    SolinVideoDecoder *video = ctx->priv_data;
    struct sockaddr_in address = {
        .sin_family = AF_INET, .sin_port = htons(SOLIN_VIDEO_PORT),
        .sin_addr.s_addr = htonl(0x0a000204), /* QEMU guest-forward endpoint */
    };
    struct solin_video_open hello = {
        SOLIN_VIDEO_MAGIC, ctx->width, ctx->height, ctx->extradata_size,
        ctx->pkt_timebase.num, ctx->pkt_timebase.den,
    };
    int32_t reply;

    video->socket = -1;
    if ((ctx->width <= 1920 && ctx->height <= 1080) ||
        ctx->width <= 0 || ctx->height <= 0 || ctx->extradata_size <= 0 ||
        ctx->extradata_size > SOLIN_VIDEO_MAX_HEADER)
        return AVERROR(ENOSYS);

    video->socket = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (video->socket < 0)
        return AVERROR(errno);
    if (connect(video->socket, (struct sockaddr *)&address, sizeof(address)) < 0) {
        struct pollfd ready = {.fd = video->socket, .events = POLLOUT};
        int error = 0;
        socklen_t length = sizeof(error);
        if (errno != EINPROGRESS)
            return AVERROR(errno);
        if (poll(&ready, 1, 350) <= 0 ||
            getsockopt(video->socket, SOL_SOCKET, SO_ERROR, &error, &length) || error)
            return AVERROR(ENOSYS);
    }

    if (!wire_io(video->socket, &hello, sizeof(hello), true) ||
        !wire_io(video->socket, ctx->extradata, ctx->extradata_size, true) ||
        !wire_io(video->socket, &reply, sizeof(reply), false) || reply)
        return AVERROR(ENOSYS);
    video->width = ctx->width;
    video->height = ctx->height;
    video->packet = av_packet_alloc();
    return video->packet ? 0 : AVERROR(ENOMEM);
}

static int read_frame(AVCodecContext *ctx, AVFrame *frame, const struct solin_video_reply *reply)
{
    SolinVideoDecoder *video = ctx->priv_data;
    int bytes;
    uint8_t *data, *payload;
    uLongf decoded;

    if (!reply->width || reply->width > SOLIN_VIDEO_MAX_WIDTH || reply->width % 2 ||
        !reply->height || reply->height > SOLIN_VIDEO_MAX_HEIGHT || reply->height % 2 ||
        (reply->depth != 8 && reply->depth != 10))
        return AVERROR_INVALIDDATA;
    frame->format = reply->depth == 10 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
    frame->width = reply->width;
    frame->height = reply->height;
    bytes = av_image_get_buffer_size(frame->format, frame->width, frame->height, 1);
    if (bytes < 0 ||
        (reply->encoding == SOLIN_VIDEO_RAW && reply->size != bytes) ||
        (reply->encoding == SOLIN_VIDEO_ZLIB && (!reply->size || reply->size >= bytes)) ||
        (reply->encoding != SOLIN_VIDEO_RAW && reply->encoding != SOLIN_VIDEO_ZLIB))
        return AVERROR_INVALIDDATA;
    if (reply->encoding == SOLIN_VIDEO_ZLIB) {
        av_fast_malloc(&video->wire_buffer, &video->wire_capacity, reply->size);
        if (!video->wire_buffer)
            return AVERROR(ENOMEM);
    }
    frame->buf[0] = av_buffer_alloc(bytes + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!frame->buf[0])
        return AVERROR(ENOMEM);
    av_image_fill_arrays(frame->data, frame->linesize, frame->buf[0]->data,
                         frame->format, frame->width, frame->height, 1);
    data = frame->buf[0]->data;
    payload = reply->encoding == SOLIN_VIDEO_ZLIB ? video->wire_buffer : data;
    decoded = bytes;
    if (!wire_io(video->socket, payload, reply->size, false) ||
        (reply->encoding == SOLIN_VIDEO_ZLIB &&
         (uncompress(data, &decoded, payload, reply->size) != Z_OK || decoded != bytes))) {
        av_frame_unref(frame);
        return AVERROR(EIO);
    }
    frame->pts = reply->pts;
    frame->duration = reply->duration;
    frame->sample_aspect_ratio = (AVRational){reply->sar_num, reply->sar_den};
    frame->color_range = reply->range;
    frame->colorspace = reply->matrix;
    frame->color_primaries = reply->primaries;
    frame->color_trc = reply->transfer;
    frame->chroma_location = reply->chroma;
    if (!video->reported) {
        av_log(ctx, AV_LOG_INFO, "Solin VideoToolbox: hardware HEVC decoding active\n");
        video->reported = true;
    }
    return 0;
}

static int switch_to_software(AVCodecContext *ctx)
{
    SolinVideoDecoder *video = ctx->priv_data;
    const AVCodec *codec = avcodec_find_decoder_by_name("hevc");
    AVCodecParameters *parameters = avcodec_parameters_alloc();
    AVCodecContext *software = codec ? avcodec_alloc_context3(codec) : NULL;
    int result = AVERROR(ENOMEM);

    close(video->socket);
    video->socket = -1;
    video->draining = false;
    video->wait_keyframe = true;
    av_log(ctx, AV_LOG_WARNING, "Solin host decoder disconnected. Resuming in software at a keyframe.\n");

    if (parameters && software) {
        result = avcodec_parameters_from_context(parameters, ctx);
        if (result >= 0) {
            parameters->width = video->width;
            parameters->height = video->height;
            result = avcodec_parameters_to_context(software, parameters);
        }
        if (result >= 0) {
            software->pkt_timebase = ctx->pkt_timebase;
            software->thread_count = 1;
            result = avcodec_open2(software, codec, NULL);
        }
    }
    avcodec_parameters_free(&parameters);
    if (result < 0)
        avcodec_free_context(&software);
    video->software = software;
    return result;
}

static int receive_software(AVCodecContext *ctx, AVFrame *frame)
{
    SolinVideoDecoder *video = ctx->priv_data;
    if (!video->software)
        return AVERROR(EIO);
    for (;;) {
        int result = avcodec_receive_frame(video->software, frame);
        if (result != AVERROR(EAGAIN))
            return result;
        if (!video->pending) {
            result = ff_decode_get_packet(ctx, video->packet);
            if (result == AVERROR_EOF)
                return avcodec_send_packet(video->software, NULL) < 0 ? result :
                       avcodec_receive_frame(video->software, frame);
            if (result < 0)
                return result;
        }
        video->pending = false;
        if (!video->wait_keyframe || (video->packet->flags & AV_PKT_FLAG_KEY)) {
            video->wait_keyframe = false;
            result = avcodec_send_packet(video->software, video->packet);
        } else {
            result = 0;
        }
        av_packet_unref(video->packet);
        if (result < 0)
            return result;
    }
}

static int receive_frame(AVCodecContext *ctx, AVFrame *frame)
{
    SolinVideoDecoder *video = ctx->priv_data;
    unsigned stalled = 0;
    while (video->socket >= 0) {
        struct solin_video_request request = {.operation = SOLIN_VIDEO_PULL};
        struct solin_video_reply reply;
        int ready = video->pending ? 0 : ff_decode_get_packet(ctx, video->packet);
        if (ready != AVERROR(EAGAIN) && ready != AVERROR_EOF && ready < 0)
            return ready;
        /* Feed more input before polling an empty host decoder again. */
        if (ready == AVERROR(EAGAIN) && video->waiting_for_packet && !video->draining)
            return ready;
        video->waiting_for_packet = false;
        video->pending = ready == 0;
        if (video->pending) {
            request = (struct solin_video_request){
                SOLIN_VIDEO_PACKET, video->packet->size, !!(video->packet->flags & AV_PKT_FLAG_KEY),
                0, video->packet->pts, video->packet->dts, video->packet->duration,
            };
        } else if (ready == AVERROR_EOF && !video->draining) {
            request.operation = SOLIN_VIDEO_DRAIN;
        }
        if (request.size > SOLIN_VIDEO_MAX_PACKET ||
            !wire_io(video->socket, &request, sizeof(request), true) ||
            !wire_io(video->socket, video->packet->data, request.size, true) ||
            !wire_io(video->socket, &reply, sizeof(reply), false) ||
            reply.result < SOLIN_VIDEO_AGAIN || reply.result > SOLIN_VIDEO_EOF)
            break;
        if (reply.result == SOLIN_VIDEO_FRAME) {
            int result = read_frame(ctx, frame, &reply);
            if (result < 0)
                break;
        }
        if (reply.consumed && video->pending) {
            av_packet_unref(video->packet);
            video->pending = false;
        }
        if (reply.consumed && request.operation == SOLIN_VIDEO_DRAIN)
            video->draining = true;
        if (reply.result == SOLIN_VIDEO_FRAME)
            return 0;
        if (reply.result == SOLIN_VIDEO_EOF)
            return AVERROR_EOF;
        if (request.operation == SOLIN_VIDEO_PULL && !video->draining) {
            video->waiting_for_packet = true;
            return AVERROR(EAGAIN);
        }
        /* An asynchronous hardware decoder can move frames between queues
           without returning one on either side of a packet submission. */
        stalled = reply.consumed && !video->draining ? 0 : stalled + 1;
        if (stalled >= 32)
            break;
    }
    if (video->socket >= 0) {
        int result = switch_to_software(ctx);
        if (result < 0)
            return result;
    }
    return receive_software(ctx, frame);
}

static void flush_decoder(AVCodecContext *ctx)
{
    SolinVideoDecoder *video = ctx->priv_data;
    av_packet_unref(video->packet);
    video->pending = video->draining = video->waiting_for_packet = false;
    if (video->socket >= 0) {
        struct solin_video_request request = {.operation = SOLIN_VIDEO_FLUSH};
        struct solin_video_reply reply;
        if (!wire_io(video->socket, &request, sizeof(request), true) ||
            !wire_io(video->socket, &reply, sizeof(reply), false) || reply.result != SOLIN_VIDEO_AGAIN)
            switch_to_software(ctx);
    }
    if (video->software)
        avcodec_flush_buffers(video->software);
}

const FFCodec ff_hevc_solin_decoder = {
    .p.name = "hevc_solin",
    CODEC_LONG_NAME("Solin host-accelerated HEVC"),
    .p.type = AVMEDIA_TYPE_VIDEO,
    .p.id = AV_CODEC_ID_HEVC,
    .p.capabilities = AV_CODEC_CAP_DELAY,
    .caps_internal = FF_CODEC_CAP_INIT_CLEANUP,
    .priv_data_size = sizeof(SolinVideoDecoder),
    .init = open_decoder,
    .close = close_decoder,
    .flush = flush_decoder,
    FF_CODEC_RECEIVE_FRAME_CB(receive_frame),
};
