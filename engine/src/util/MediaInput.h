#pragma once

extern "C" {
#include <libavformat/avformat.h>
}

namespace xleth {

// Opens a media FILE. avformat_open_input also accepts URLs (http, tcp, concat...),
// and these paths can come from a project somebody else made.
inline int openMediaFile(AVFormatContext** ctx, const char* path)
{
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    const int rc = avformat_open_input(ctx, path, nullptr, &options);
    av_dict_free(&options);
    return rc;
}

} // namespace xleth
