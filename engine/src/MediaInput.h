#pragma once
// The one way the engine opens a media file with FFmpeg.
//
// Paths come from project files, which people share. avformat_open_input() also
// takes URLs, and playlist formats (HLS, concat, ...) name further URLs inside the
// file, so a plain open lets a project make XLETH contact any server or read other
// local protocols (pipe:, subfile:, ...). XLETH only ever imports files.

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

namespace xleth {

// Same contract as avformat_open_input(ctx, path, nullptr, nullptr).
inline int openMediaFile(AVFormatContext** ctx, const char* path)
{
    AVDictionary* options = nullptr;
    int ret = av_dict_set(&options, "protocol_whitelist", "file", 0);
    if (ret >= 0)
        ret = avformat_open_input(ctx, path, nullptr, &options);
    av_dict_free(&options);
    return ret;
}

} // namespace xleth
