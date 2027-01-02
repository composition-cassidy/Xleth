#pragma once
// The one rule for which way up a picture is, used by every reader of a source:
// phones film on their side and write the turn into the file (container matrix,
// H.264/HEVC orientation message, photo EXIF). FFmpeg puts all three on the
// decoded frame as a display matrix and turns nothing itself.
//
// A source's turn is read once, when it is imported, and saved with it
// (SourceMedia::rotation). Files made from a source, proxies and posters, hold the
// picture as filmed, so the saved turn applies to whichever file a frame is read
// from, exactly once. Header-only, include it where FFmpeg is linked.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <algorithm>

extern "C" {
#include <libavutil/frame.h>
}

namespace xleth {

// Flip the picture left to right if `mirrored`, then turn it `rotation` degrees
// clockwise (0, 90, 180 or 270) to see it upright.
// shortcut: only the media browser's pictures honour `mirrored`, save it beside the rotation if mirrored files turn up.
struct VideoTurn {
    int  rotation = 0;
    bool mirrored = false;
};

inline bool isQuarterTurn(int rotation) { return rotation == 90 || rotation == 270; }

inline VideoTurn videoTurnOf(const AVFrame* f)
{
    // x' = m[0]x + m[3]y, y' = m[1]x + m[4]y, y pointing down. Cameras only write quarter turns and flips.
    int32_t m[9];
    const AVFrameSideData* sd = av_frame_get_side_data(f, AV_FRAME_DATA_DISPLAYMATRIX);
    if (!sd || sd->size < sizeof m) return {};
    std::memcpy(m, sd->data, sizeof m);
    const double a = m[0], b = m[1], c = m[3], d = m[4];
    VideoTurn t;
    t.mirrored = a * d - b * c < 0.0;
    const double flip = t.mirrored ? -1.0 : 1.0;
    if (std::abs(b) + std::abs(c) > std::abs(a) + std::abs(d)) t.rotation = b * flip > 0.0 ? 90 : 270;
    else                                                       t.rotation = a * flip < 0.0 ? 180 : 0;
    return t;
}

// Copies one plane upright. w and h are the plane as filmed; dst is h x w pixels
// after a quarter turn. Bpp = bytes per pixel.
template <int Bpp>
inline void turnPlane(const uint8_t* src, ptrdiff_t srcStride, int w, int h,
                      uint8_t* dst, ptrdiff_t dstStride, VideoTurn turn)
{
    const ptrdiff_t right = turn.mirrored ? -Bpp : Bpp, down = srcStride;
    const ptrdiff_t lastCol = (w - 1) * right, lastRow = (h - 1) * down;
    if (turn.mirrored) src -= lastCol;
    ptrdiff_t start = 0, stepX = right, stepY = down;   // where dst (0,0) comes from, and its neighbours
    switch (turn.rotation) {
        case 90:  start = lastRow;           stepX = -down;  stepY = right;  break;
        case 180: start = lastRow + lastCol; stepX = -right; stepY = -down;  break;
        case 270: start = lastCol;           stepX = down;   stepY = -right; break;
        default: break;
    }
    const int outW = isQuarterTurn(turn.rotation) ? h : w, outH = isQuarterTurn(turn.rotation) ? w : h;
    // In tiles: a quarter turn walks the source down its columns.
    constexpr int kTile = 32;
    for (int ty = 0; ty < outH; ty += kTile)
        for (int tx = 0; tx < outW; tx += kTile)
            for (int y = ty; y < std::min(ty + kTile, outH); ++y) {
                const uint8_t* from = src + start + y * stepY + tx * stepX;
                uint8_t*       to   = dst + y * dstStride + static_cast<ptrdiff_t>(tx) * Bpp;
                for (int x = tx; x < std::min(tx + kTile, outW); ++x, from += stepX, to += Bpp)
                    std::memcpy(to, from, Bpp);
            }
}

} // namespace xleth
