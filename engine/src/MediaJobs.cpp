#include "MediaJobs.h"

#include "HardwareTier.h"
#include "util/MediaInput.h"
#include "util/VideoColour.h"

#include <juce_core/juce_core.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/display.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace xleth {
namespace {

using json  = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Stop  = std::function<bool()>;

template <auto Free> struct FreeWith {
    template <class T> void operator()(T* p) const { Free(&p); }
};
using FormatPtr = std::unique_ptr<AVFormatContext, FreeWith<avformat_close_input>>;
using CodecPtr  = std::unique_ptr<AVCodecContext, FreeWith<avcodec_free_context>>;
using FramePtr  = std::unique_ptr<AVFrame, FreeWith<av_frame_free>>;
using PacketPtr = std::unique_ptr<AVPacket, FreeWith<av_packet_free>>;
using SwrPtr    = std::unique_ptr<SwrContext, FreeWith<swr_free>>;
struct FreeSws { void operator()(SwsContext* p) const { sws_freeContext(p); } };
struct FreeOutput {
    void operator()(AVFormatContext* p) const { avio_closep(&p->pb); avformat_free_context(p); }
};
using OutputPtr = std::unique_ptr<AVFormatContext, FreeOutput>;

int check(int rc, const char* what)
{
    if (rc >= 0) return rc;
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(rc, text, sizeof text);
    throw std::runtime_error(std::string(what) + ": " + text);
}

template <class P> P need(P p)
{
    if (!p) throw std::bad_alloc();
    return p;
}

FormatPtr openInput(const std::string& path, const Stop& stop)
{
    AVFormatContext* fmt = need(avformat_alloc_context());
    fmt->interrupt_callback = { [](void* s) { return (*static_cast<const Stop*>(s))() ? 1 : 0; },
                                const_cast<Stop*>(&stop) };
    check(openMediaFile(&fmt, path.c_str()), "open");   // frees fmt when it fails
    FormatPtr input(fmt);
    avformat_find_stream_info(fmt, nullptr);             // what it found before an error still counts
    if (stop()) throw std::runtime_error("timed out");
    return input;
}

CodecPtr openDecoder(AVFormatContext* fmt, int stream)
{
    check(stream, "no such stream");
    const AVStream* st = fmt->streams[stream];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) throw std::runtime_error("no decoder");
    CodecPtr dec(need(avcodec_alloc_context3(codec)));
    check(avcodec_parameters_to_context(dec.get(), st->codecpar), "codec parameters");
    dec->pkt_timebase = st->time_base;
    dec->thread_count = hw::proxyDecodeThreads();
    dec->max_pixels   = 16384LL * 16384;   // a broken header can ask for gigabytes
    check(avcodec_open2(dec.get(), codec, nullptr), "open decoder");
    return dec;
}

// Goes to the last seekable point before `seconds` and returns that moment as a file
// timestamp in microseconds. Decoding starts earlier, so drop what comes before it.
int64_t seekTo(AVFormatContext* fmt, double seconds)
{
    int64_t target = static_cast<int64_t>(seconds * AV_TIME_BASE);
    if (fmt->start_time != AV_NOPTS_VALUE) target += fmt->start_time;
    int64_t seek = target;
    if (!(fmt->iformat->flags & AVFMT_SEEK_TO_PTS))      // it seeks by decode time, which B-frames put earlier
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            if (fmt->streams[i]->codecpar->video_delay) { seek -= 3 * AV_TIME_BASE / 23; break; }
    avformat_seek_file(fmt, -1, INT64_MIN, seek, seek, 0);   // refused: read from the start
    return target;
}

// Feeds `stream` through `dec` until onFrame returns false or the file ends. Damaged
// packets are skipped: a truncated recording still gives what it has.
void decode(AVFormatContext* fmt, AVCodecContext* dec, int stream, const Stop& stop,
            const std::function<bool(AVFrame*)>& onFrame)
{
    for (unsigned i = 0; i < fmt->nb_streams; ++i)
        if (static_cast<int>(i) != stream) fmt->streams[i]->discard = AVDISCARD_ALL;
    PacketPtr packet(need(av_packet_alloc()));
    FramePtr  frame(need(av_frame_alloc()));
    for (bool draining = false; !draining;) {
        const int rc = av_read_frame(fmt, packet.get());
        if (stop()) throw std::runtime_error("timed out");
        if (rc == AVERROR(EIO)) check(rc, "read");
        draining = rc < 0;
        if (!draining && packet->stream_index != stream) { av_packet_unref(packet.get()); continue; }
        avcodec_send_packet(dec, draining ? nullptr : packet.get());
        av_packet_unref(packet.get());
        while (avcodec_receive_frame(dec, frame.get()) >= 0) {
            if (stop()) throw std::runtime_error("timed out");
            if (!onFrame(frame.get())) return;
        }
    }
}

// ── pictures ─────────────────────────────────────────────────────────────────

std::string toBase64(const AVPacket& p)
{
    return juce::Base64::toBase64(p.data, static_cast<size_t>(p.size)).toStdString();
}

// Scales the picture, turns it the way its file says it was shot, centres it on a
// black canvas and encodes that as a JPEG. 0 = the picture's own size.
std::string toJpeg(const AVFrame* src, int fitW, int fitH, bool pad)
{
    // x' = m[0]x + m[3]y, y' = m[1]x + m[4]y. Cameras only write quarter turns and flips.
    int32_t m[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    if (const auto* sd = av_frame_get_side_data(src, AV_FRAME_DATA_DISPLAYMATRIX); sd && sd->size >= sizeof m)
        std::copy_n(reinterpret_cast<const int32_t*>(sd->data), 9, m);
    const auto size = [](int32_t v) { return std::abs(static_cast<int64_t>(v)); };
    const bool turned = size(m[1]) + size(m[3]) > size(m[0]) + size(m[4]);

    const int64_t w = turned ? src->height : src->width, h = turned ? src->width : src->height;
    if (w <= 0 || h <= 0) throw std::runtime_error("empty picture");
    int outW = static_cast<int>(w), outH = static_cast<int>(h);
    if (fitW > 0) {
        outW = fitW;
        outH = static_cast<int>(std::clamp<int64_t>(av_rescale(fitW, h, w * 2) * 2, 2, 65500));
        if (fitH > 0) {
            outW = static_cast<int>(std::clamp<int64_t>(av_rescale(fitH, w, h), 1, fitW));
            outH = static_cast<int>(std::clamp<int64_t>(av_rescale(fitW, h, w), 1, fitH));
        }
    }
    const int scaledW = turned ? outH : outW, scaledH = turned ? outW : outH;

    const auto newFrame = [](int fw, int fh) {
        FramePtr f(need(av_frame_alloc()));
        f->format = AV_PIX_FMT_YUVJ420P;
        f->width  = fw;
        f->height = fh;
        check(av_frame_get_buffer(f.get(), 0), "picture buffer");
        return f;
    };
    FramePtr scaled = newFrame(scaledW, scaledH);
    const std::unique_ptr<SwsContext, FreeSws> sws(createSwsWithColour(
        src->width, src->height, static_cast<AVPixelFormat>(src->format), videoColourOf(src),
        scaledW, scaledH, AV_PIX_FMT_YUVJ420P, { AVCOL_SPC_SMPTE170M, true }, SWS_BICUBIC));   // what JPEG means
    if (!sws) throw std::runtime_error("unsupported pixel format");
    check(sws_scale(sws.get(), src->data, src->linesize, 0, src->height, scaled->data, scaled->linesize), "scale");

    FramePtr out = newFrame(pad ? fitW : outW, pad ? fitH : outH);
    const int left = (out->width - outW) / 2 & ~1, top = (out->height - outH) / 2 & ~1;
    for (int p = 0; p < 3; ++p) {
        const int half = p > 0 ? 1 : 0;              // the colour planes are half as wide and high
        const auto side = [half](int v) { return (v + half) >> half; };
        for (int y = 0; y < side(out->height); ++y)
            std::fill_n(out->data[p] + y * out->linesize[p], side(out->width), static_cast<uint8_t>(half ? 128 : 0));
        for (int y = 0; y < side(outH); ++y) {
            uint8_t* row = out->data[p] + (side(top) + y) * out->linesize[p] + side(left);
            for (int x = 0; x < side(outW); ++x) {
                int sx = turned ? y : x, sy = turned ? x : y;
                if (m[turned ? 1 : 0] < 0) sx = side(scaledW) - 1 - sx;
                if (m[turned ? 3 : 4] < 0) sy = side(scaledH) - 1 - sy;
                row[x] = scaled->data[p][sy * scaled->linesize[p] + sx];
            }
        }
    }

    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!codec) throw std::runtime_error("no JPEG encoder");
    CodecPtr enc(need(avcodec_alloc_context3(codec)));
    enc->width          = out->width;
    enc->height         = out->height;
    enc->pix_fmt        = AV_PIX_FMT_YUVJ420P;
    enc->time_base      = { 1, 25 };
    enc->flags         |= AV_CODEC_FLAG_QSCALE;
    enc->global_quality = FF_QP2LAMBDA * 4;
    out->quality        = enc->global_quality;
    out->pts            = 0;
    check(avcodec_open2(enc.get(), codec, nullptr), "open JPEG encoder");
    check(avcodec_send_frame(enc.get(), out.get()), "encode JPEG");
    avcodec_send_frame(enc.get(), nullptr);
    PacketPtr packet(need(av_packet_alloc()));
    check(avcodec_receive_packet(enc.get(), packet.get()), "encode JPEG");
    return toBase64(*packet);
}

json picture(const json& request, const std::string& kind, const Stop& stop)
{
    FormatPtr input = openInput(request.at("path"), stop);
    AVFormatContext* fmt = input.get();
    int stream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (kind == "cover") {
        stream = AVERROR_STREAM_NOT_FOUND;
        for (unsigned i = 0, videos = 0; i < fmt->nb_streams; ++i)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && ++videos == 2) stream = static_cast<int>(i);
        if (stream >= 0 && fmt->streams[stream]->codecpar->codec_id == AV_CODEC_ID_PNG) {
            const AVPacket& art = fmt->streams[stream]->attached_pic;
            if (art.size > 0) return { { "png", toBase64(art) } };
        }
    }
    CodecPtr dec = openDecoder(fmt, stream);
    int64_t from = INT64_MIN;
    if (kind == "frame")
        from = av_rescale_q(seekTo(fmt, request.at("seek")), AV_TIME_BASE_Q, fmt->streams[stream]->time_base);

    std::string jpeg;
    decode(fmt, dec.get(), stream, stop, [&](AVFrame* f) {
        if (f->best_effort_timestamp != AV_NOPTS_VALUE && f->best_effort_timestamp < from) return true;
        jpeg = kind == "still" ? toJpeg(f, 320, 0, false)
             : kind == "cover" ? toJpeg(f, 0, 0, false)
                               : toJpeg(f, 320, 180, true);
        return false;
    });
    if (jpeg.empty()) throw std::runtime_error("no picture");
    return { { "jpeg", jpeg } };
}

// ── audio ────────────────────────────────────────────────────────────────────

// 16-bit PCM at the source's own rate and channels.
void writeWav(const json& request, const std::string& output, bool& created, const Stop& stop)
{
    FormatPtr input = openInput(request.at("path"), stop);
    AVFormatContext* fmt = input.get();
    const int stream = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    CodecPtr dec = openDecoder(fmt, stream);
    const AVRational timeBase = fmt->streams[stream]->time_base;
    const bool ranged = request.contains("start");
    const int64_t fromUs = ranged ? seekTo(fmt, request.at("start")) : 0;

    OutputPtr wav;
    PacketPtr packet(need(av_packet_alloc()));
    SwrPtr    swr;
    FramePtr  format(need(av_frame_alloc()));        // what swr was set up for
    std::vector<int16_t> samples;
    int     rate = 0, channels = 0;
    int64_t from = INT64_MIN, left = INT64_MAX, next = AV_NOPTS_VALUE, written = 0;

    decode(fmt, dec.get(), stream, stop, [&](AVFrame* f) {
        if (f->nb_samples <= 0 || f->sample_rate <= 0 || f->ch_layout.nb_channels <= 0) return true;
        if (!wav) {
            rate     = f->sample_rate;
            channels = f->ch_layout.nb_channels;
            if (ranged) {
                from = av_rescale_q(fromUs, AV_TIME_BASE_Q, { 1, rate });
                left = static_cast<int64_t>(std::llround(request.at("length").get<double>() * rate));
            }
            AVFormatContext* raw = nullptr;
            check(avformat_alloc_output_context2(&raw, nullptr, "wav", output.c_str()), "WAV");
            wav.reset(raw);
            AVCodecParameters* par = need(avformat_new_stream(raw, nullptr))->codecpar;
            par->codec_type  = AVMEDIA_TYPE_AUDIO;
            par->codec_id    = AV_CODEC_ID_PCM_S16LE;
            par->format      = AV_SAMPLE_FMT_S16;
            par->sample_rate = rate;
            par->block_align = channels * 2;
            par->bit_rate    = static_cast<int64_t>(rate) * channels * 16;
            par->bits_per_coded_sample = 16;
            check(av_channel_layout_copy(&par->ch_layout, &f->ch_layout), "WAV");
            check(avio_open(&raw->pb, output.c_str(), AVIO_FLAG_WRITE), "create WAV");
            created = true;
            check(avformat_write_header(raw, nullptr), "write WAV");
        }
        if (!swr || f->format != format->format || f->sample_rate != format->sample_rate
            || av_channel_layout_compare(&f->ch_layout, &format->ch_layout) != 0) {
            SwrContext* raw = nullptr;
            check(swr_alloc_set_opts2(&raw, &wav->streams[0]->codecpar->ch_layout, AV_SAMPLE_FMT_S16, rate,
                                      &f->ch_layout, static_cast<AVSampleFormat>(f->format), f->sample_rate, 0, nullptr),
                  "convert audio");
            swr.reset(raw);
            check(swr_init(raw), "convert audio");
            format->format      = f->format;
            format->sample_rate = f->sample_rate;
            check(av_channel_layout_copy(&format->ch_layout, &f->ch_layout), "convert audio");
        }
        const int room = check(swr_get_out_samples(swr.get(), f->nb_samples), "convert audio");
        samples.resize(static_cast<size_t>(room) * channels);
        uint8_t* data = reinterpret_cast<uint8_t*>(samples.data());
        const int64_t count = check(swr_convert(swr.get(), &data, room,
            const_cast<const uint8_t**>(f->extended_data), f->nb_samples), "convert audio");

        // Containers round timestamps, some to a whole millisecond; count samples instead
        // until one is really out of place.
        int64_t at = f->best_effort_timestamp == AV_NOPTS_VALUE ? next
                   : av_rescale_q(f->best_effort_timestamp, timeBase, { 1, rate });
        if (next != AV_NOPTS_VALUE && std::llabs(at - next) < rate / 200) at = next;
        if (at == AV_NOPTS_VALUE) at = 0;
        next = at + count;

        const int64_t skip = std::clamp<int64_t>(from > at ? from - at : 0, 0, count);
        const int64_t take = std::min(count - skip, left);
        if (take > 0) {
            packet->data = data + skip * channels * 2;
            packet->size = static_cast<int>(take * channels * 2);
            packet->pts = packet->dts = av_rescale_q(written, { 1, rate }, wav->streams[0]->time_base);
            check(av_write_frame(wav.get(), packet.get()), "write WAV");
            written += take;
            left    -= take;
        }
        return left > 0;
    });
    if (written == 0) throw std::runtime_error("no audio in that range");
    check(av_write_trailer(wav.get()), "write WAV");
    check(avio_closep(&wav->pb), "write WAV");
}

json probe(const json& request, const Stop& stop)
{
    FormatPtr input = openInput(request.at("path"), stop);
    json result = json::object();
    if (input->duration != AV_NOPTS_VALUE) result["duration"] = input->duration / static_cast<double>(AV_TIME_BASE);
    for (unsigned i = 0; i < input->nb_streams; ++i) {
        const AVCodecParameters* par = input->streams[i]->codecpar;
        if (par->codec_type != AVMEDIA_TYPE_AUDIO || par->sample_rate <= 0) continue;
        AVChannelLayout channels = {};                   // plain WAVs do not name theirs
        if (par->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&channels, par->ch_layout.nb_channels);
        else check(av_channel_layout_copy(&channels, &par->ch_layout), "channel layout");
        char layout[64] = {};
        av_channel_layout_describe(&channels, layout, sizeof layout);
        av_channel_layout_uninit(&channels);
        result["audio"] = { { "sampleRate", par->sample_rate }, { "channels", par->ch_layout.nb_channels }, { "layout", layout } };
        break;
    }
    return result;
}

json runJob(const json& request, const Stop& stop)
{
    const std::string kind = request.at("kind");
    if (kind == "probe") return probe(request, stop);
    if (kind == "still" || kind == "cover" || kind == "frame") return picture(request, kind, stop);
    if (kind != "audio") throw std::runtime_error("unknown kind");
    const std::string output = request.at("output");
    bool created = false;
    try {
        writeWav(request, output, created, stop);
    } catch (...) {
        std::error_code ec;
        if (created) std::filesystem::remove(std::u8string(output.begin(), output.end()), ec);
        throw;
    }
    return json::object();
}

// A read from a drive that stopped answering never returns to FFmpeg's own check.
void interruptRead(std::thread& thread)
{
#ifdef _WIN32
    CancelSynchronousIo(thread.native_handle());
#else
    (void) thread;
#endif
}

} // namespace

MediaJobs::~MediaJobs()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    for (auto& w : workers_) {
#ifdef _WIN32
        while (WaitForSingleObject(w->thread.native_handle(), 20) == WAIT_TIMEOUT) interruptRead(w->thread);
#endif
        w->thread.join();
    }
}

void MediaJobs::start(json request)
{
    request.at("id");   // throws here, at the caller, rather than on a worker
    request.at("timeoutMs").get<int>();
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(std::move(request));
    if (queue_.size() > idle_ && workers_.size() < kMaxThreads) {
        workers_.push_back(std::make_unique<Worker>());
        Worker& w = *workers_.back();
        w.thread = std::thread([this, &w] { run(w); });
    }
    wake_.notify_one();
}

json MediaJobs::takeFinished()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& w : workers_) {
        if (w->id.is_null() || Clock::now() < w->deadline) continue;
        interruptRead(w->thread);
        if (!w->reported) finished_.push_back({ { "id", w->id }, { "ok", false }, { "error", "timed out" } });
        w->reported = true;
    }
    return std::exchange(finished_, json::array());
}

void MediaJobs::run(Worker& self)
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    for (std::unique_lock<std::mutex> lock(mutex_);;) {
        ++idle_;
        wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        --idle_;
        if (stopping_) return;
        const json request = std::move(queue_.front());
        queue_.pop_front();
        self.id       = request.at("id");
        self.deadline = Clock::now() + std::chrono::milliseconds(request.at("timeoutMs").get<int>());
        self.reported = false;
        lock.unlock();

        json result;
        try {
            result = runJob(request, [this, &self] { return stopping_ || Clock::now() >= self.deadline; });
            result["ok"] = true;
        } catch (const std::exception& e) {
            result = { { "ok", false }, { "error", e.what() } };
        }

        lock.lock();
        result["id"] = std::exchange(self.id, nullptr);
        if (!self.reported) finished_.push_back(std::move(result));
    }
}

} // namespace xleth
