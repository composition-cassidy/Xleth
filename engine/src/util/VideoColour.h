#pragma once
// The one rule for what a YUV frame's numbers mean, used by every YUV<->RGB
// conversion on the CPU and the GPU:
//   matrix  the frame's tag; untagged = BT.709 for HD, BT.601 below it (the size
//           test the export tags its own files with, FFmpegMuxer's isHdColourSize)
//   range   the frame's tag; untagged = limited, except the yuvj formats
// swscale never reads a frame's tags itself: without setSwsColour() it converts
// everything as BT.601. Header-only, include it where FFmpeg is linked.

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace xleth {

struct VideoColour {
    AVColorSpace matrix    = AVCOL_SPC_BT709;   // BT709, SMPTE170M (= BT.601), BT2020_NCL or SMPTE240M
    bool         fullRange = false;
};

inline VideoColour resolveVideoColour(AVColorSpace tag, AVColorRange range, AVPixelFormat fmt, int w, int h)
{
    VideoColour c;
    switch (tag) {
        case AVCOL_SPC_BT709:
        case AVCOL_SPC_SMPTE240M:
        case AVCOL_SPC_BT2020_NCL: c.matrix = tag; break;
        case AVCOL_SPC_BT2020_CL:  c.matrix = AVCOL_SPC_BT2020_NCL; break;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
        case AVCOL_SPC_FCC:        c.matrix = AVCOL_SPC_SMPTE170M; break;
        default: c.matrix = (h >= 720 || w >= 1280) ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    }
    switch (fmt) {
        case AV_PIX_FMT_YUVJ420P: case AV_PIX_FMT_YUVJ422P: case AV_PIX_FMT_YUVJ444P:
        case AV_PIX_FMT_YUVJ440P: case AV_PIX_FMT_YUVJ411P: c.fullRange = true; break;
        default: {
            // An RGB frame's range tag is about its RGB values, not about a YUV copy of it.
            const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(fmt);
            c.fullRange = range == AVCOL_RANGE_JPEG && !(d && (d->flags & AV_PIX_FMT_FLAG_RGB));
        }
    }
    return c;
}

inline VideoColour videoColourOf(const AVFrame* f)
{
    return resolveVideoColour(f->colorspace, f->color_range, static_cast<AVPixelFormat>(f->format),
                              f->width, f->height);
}

// Tell a scaler what its YUV side(s) mean. The RGB side of a conversion ignores
// its half, so pass the YUV colour twice. Cheap when nothing changed.
inline void setSwsColour(SwsContext* sws, VideoColour from, VideoColour to)
{
    sws_setColorspaceDetails(sws, sws_getCoefficients(from.matrix), from.fullRange,
                             sws_getCoefficients(to.matrix), to.fullRange, 0, 1 << 16, 1 << 16);
}

// A scaler between two YUV formats that may differ in matrix or range. The ranges
// must be known before init, or swscale picks a same-size shortcut that skips the
// range conversion.
inline SwsContext* createSwsWithColour(int srcW, int srcH, AVPixelFormat srcFmt, VideoColour from,
                                       int dstW, int dstH, AVPixelFormat dstFmt, VideoColour to, int flags)
{
    // A matrix change goes through RGB, and swscale's 16-bit RGB step returns wrong
    // colours for bilinear at an unchanged size (FFmpeg 8.1). Bicubic takes another path.
    if (from.matrix != to.matrix && (flags & SWS_BILINEAR)) flags = (flags & ~SWS_BILINEAR) | SWS_BICUBIC;
    SwsContext* sws = sws_alloc_context();
    if (!sws) return nullptr;
    sws->src_w = srcW;  sws->src_h = srcH;  sws->src_format = srcFmt;  sws->src_range = from.fullRange;
    sws->dst_w = dstW;  sws->dst_h = dstH;  sws->dst_format = dstFmt;  sws->dst_range = to.fullRange;
    sws->flags = static_cast<unsigned>(flags);
    if (sws_init_context(sws, nullptr, nullptr) < 0) { sws_freeContext(sws); return nullptr; }
    setSwsColour(sws, from, to);
    return sws;
}

} // namespace xleth
