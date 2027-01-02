#pragma once

#include "util/VideoColour.h"

#include <cstdint>
#include <string>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
}

class VideoDecoder {
public:
    struct DecodedFrame {
        std::vector<uint8_t> yPlane;
        std::vector<uint8_t> uPlane;
        std::vector<uint8_t> vPlane;
        int yStride = 0, uStride = 0, vStride = 0;
        int width = 0, height = 0;
        int frameNumber = 0;
        xleth::VideoColour colour;   // what the YUV values mean
        int fileRotation = 0;        // the turn the file asks for, applied or not
    };

    VideoDecoder();
    ~VideoDecoder();

    // Open a video file. Returns true on success.
    // `rotation` turns every frame, and the size reported below, that many degrees
    // clockwise: pass SourceMedia::turn() for a source's own file or a proxy of it.
    bool open(const std::string& filePath, int rotation = 0);
    // The same with the turn the file itself asks for, which getRotation() then
    // tells. Reads the first frame. For a file that is being added.
    bool openUpright(const std::string& filePath);
    void close();
    bool isOpen() const;

    // Seek to a specific time and decode that frame.
    bool seekAndDecode(double timeSeconds, DecodedFrame& outFrame);

    // Decode the next sequential frame.
    bool decodeNext(DecodedFrame& outFrame);

    // Video info
    int    getWidth()       const;
    int    getHeight()      const;
    int    getRotation()    const;
    double getFPS()         const;

    /** The source's EXACT frame rate. Prefer this over getFPS(): 23.976 fps is
     *  24000/1001 and no double survives the round trip through a frame index
     *  without drifting. See render/FrameRateMath.h. */
    AVRational getFrameRateRational() const;

    double getDuration()    const;
    int    getTotalFrames() const;

    // Timestamp -> frame number conversion
    int    timeToFrame(double seconds)     const;

private:
    AVFormatContext* formatCtx_ = nullptr;
    AVCodecContext*  codecCtx_  = nullptr;
    AVFrame*         frame_     = nullptr;
    AVFrame*         yuvFrame_  = nullptr;  // conversion target when src isn't YUV420P
    AVPacket*        packet_    = nullptr;
    SwsContext*      swsCtx_    = nullptr;  // pixel-format conversion
    int              videoStreamIdx_ = -1;

    double     fps_       = 30.0;          // av_q2d(frameRate_), kept for existing callers
    AVRational frameRate_  = {30, 1};       // the authority
    double duration_ = 0.0;
    int    width_    = 0;
    int    height_   = 0;
    int    rotation_ = 0;          // width_ and height_ are the picture before it

    // Decode packets forward until we have a frame at or past targetPTS.
    bool decodeUntilFrame(int64_t targetPTS, DecodedFrame& outFrame);

    // Copy (and optionally convert) a decoded AVFrame into outFrame.
    void copyFrameToOutput(AVFrame* src, DecodedFrame& outFrame);
};
