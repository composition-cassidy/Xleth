#include "WaveformMipmap.h"
#include "../util/MediaInput.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
}

// ── Debug logging (gated behind XLETH_DEBUG) ─────────────────────────────────
#ifdef XLETH_DEBUG
#include <chrono>
namespace {
void wfmLog(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[WaveformMipmap] ");
    vfprintf(stderr, fmt, args);
    fprintf(stderr, "\n");
    va_end(args);
    fflush(stderr);
}
} // anon
#define WFM_LOG(...) wfmLog(__VA_ARGS__)
#else
#define WFM_LOG(...) ((void)0)
#endif

// ── FNV-1a 64-bit hash helpers ──────────────────────────────────────────────
namespace {

constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime  = 1099511628211ULL;

uint64_t fnv1a(const uint8_t* data, size_t len, uint64_t h = kFnvOffset)
{
    for (size_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= kFnvPrime;
    }
    return h;
}

uint64_t fnv1aMixU64(uint64_t value, uint64_t h)
{
    uint8_t bytes[8];
    std::memcpy(bytes, &value, 8);
    return fnv1a(bytes, 8, h);
}

} // anon


// ── FFmpeg fallback: decode audio from video containers ─────────────────────
// Used when JUCE AudioFormatManager can't read the file (MP4, MKV, MOV, etc.).
// Preserves source sample rate and channel count — only converts sample format
// to float.  Pattern follows SampleBank::loadSampleFromSource() (SampleBank.cpp).
namespace {

bool decodeAudioWithFFmpeg(const std::string& filePath,
                           juce::AudioBuffer<float>& outBuffer,
                           int& outSampleRate,
                           int& outNumChannels)
{
    // ── 1. Open container ───────────────────────────────────────────────────
    AVFormatContext* fmtCtx = nullptr;
    if (xleth::openMediaFile(&fmtCtx, filePath.c_str()) < 0) {
        WFM_LOG("FFmpeg: cannot open %s", filePath.c_str());
        return false;
    }

    if (avformat_find_stream_info(fmtCtx, nullptr) < 0) {
        WFM_LOG("FFmpeg: no stream info in %s", filePath.c_str());
        avformat_close_input(&fmtCtx);
        return false;
    }

    // ── 2. Find best audio stream ───────────────────────────────────────────
    const AVCodec* codec = nullptr;
    int streamIdx = av_find_best_stream(fmtCtx, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (streamIdx < 0 || codec == nullptr) {
        WFM_LOG("FFmpeg: no audio stream in %s", filePath.c_str());
        avformat_close_input(&fmtCtx);
        return false;
    }

    AVStream* stream = fmtCtx->streams[streamIdx];

    // ── 3. Decoder context ──────────────────────────────────────────────────
    AVCodecContext* decCtx = avcodec_alloc_context3(codec);
    if (!decCtx) {
        avformat_close_input(&fmtCtx);
        return false;
    }

    avcodec_parameters_to_context(decCtx, stream->codecpar);
    if (avcodec_open2(decCtx, codec, nullptr) < 0) {
        WFM_LOG("FFmpeg: cannot open codec for %s", filePath.c_str());
        avcodec_free_context(&decCtx);
        avformat_close_input(&fmtCtx);
        return false;
    }

    const int numCh = decCtx->ch_layout.nb_channels;
    const int srcRate = decCtx->sample_rate;
    if (numCh <= 0 || srcRate <= 0) {
        avcodec_free_context(&decCtx);
        avformat_close_input(&fmtCtx);
        return false;
    }

    // ── 4. Resampler: source format → float, preserve rate & channels ───────
    SwrContext* swr = nullptr;
    AVChannelLayout outLayout;
    av_channel_layout_copy(&outLayout, &decCtx->ch_layout);

    int ret = swr_alloc_set_opts2(&swr,
        &outLayout,              AV_SAMPLE_FMT_FLT,  srcRate,   // output
        &decCtx->ch_layout,      decCtx->sample_fmt,  srcRate,   // input
        0, nullptr);

    if (ret < 0 || swr_init(swr) < 0) {
        WFM_LOG("FFmpeg: resampler init failed for %s", filePath.c_str());
        if (swr) swr_free(&swr);
        av_channel_layout_uninit(&outLayout);
        avcodec_free_context(&decCtx);
        avformat_close_input(&fmtCtx);
        return false;
    }

    // ── 5. Decode entire file ───────────────────────────────────────────────
    // Estimate total samples for reservation
    int64_t estSamples = 0;
    if (fmtCtx->duration > 0)
        estSamples = static_cast<int64_t>(
            (static_cast<double>(fmtCtx->duration) / AV_TIME_BASE) * srcRate);

    std::vector<std::vector<float>> channels(static_cast<size_t>(numCh));
    for (auto& ch : channels)
        ch.reserve(estSamples > 0 ? static_cast<size_t>(estSamples + 4096) : 1048576);

    AVPacket* pkt   = av_packet_alloc();
    AVFrame*  frame = av_frame_alloc();

    auto processFrame = [&](AVFrame* f) {
        int outSamples = swr_get_out_samples(swr, f->nb_samples);
        if (outSamples <= 0) return;

        uint8_t* outBuf[1] = { nullptr };
        int outBufSize = av_samples_get_buffer_size(
            nullptr, numCh, outSamples, AV_SAMPLE_FMT_FLT, 0);
        outBuf[0] = static_cast<uint8_t*>(av_malloc(static_cast<size_t>(outBufSize)));

        int converted = swr_convert(swr, outBuf, outSamples,
            const_cast<const uint8_t**>(f->extended_data), f->nb_samples);

        if (converted > 0) {
            const float* interleaved = reinterpret_cast<const float*>(outBuf[0]);
            for (int i = 0; i < converted; ++i) {
                for (int c = 0; c < numCh; ++c) {
                    channels[static_cast<size_t>(c)].push_back(
                        interleaved[i * numCh + c]);
                }
            }
        }

        av_freep(&outBuf[0]);
    };

    while (av_read_frame(fmtCtx, pkt) >= 0) {
        if (pkt->stream_index == streamIdx) {
            ret = avcodec_send_packet(decCtx, pkt);
            while (ret >= 0) {
                ret = avcodec_receive_frame(decCtx, frame);
                if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                if (ret < 0) break;
                processFrame(frame);
            }
        }
        av_packet_unref(pkt);
    }

    // Flush decoder
    avcodec_send_packet(decCtx, nullptr);
    while (true) {
        ret = avcodec_receive_frame(decCtx, frame);
        if (ret == AVERROR_EOF || ret < 0) break;
        processFrame(frame);
    }

    // Flush resampler
    {
        int outSamples = swr_get_out_samples(swr, 0);
        if (outSamples > 0) {
            uint8_t* outBuf[1] = { nullptr };
            int outBufSize = av_samples_get_buffer_size(
                nullptr, numCh, outSamples, AV_SAMPLE_FMT_FLT, 0);
            outBuf[0] = static_cast<uint8_t*>(av_malloc(static_cast<size_t>(outBufSize)));
            int converted = swr_convert(swr, outBuf, outSamples, nullptr, 0);
            if (converted > 0) {
                const float* interleaved = reinterpret_cast<const float*>(outBuf[0]);
                for (int i = 0; i < converted; ++i) {
                    for (int c = 0; c < numCh; ++c) {
                        channels[static_cast<size_t>(c)].push_back(
                            interleaved[i * numCh + c]);
                    }
                }
            }
            av_freep(&outBuf[0]);
        }
    }

    // ── 6. Clean up FFmpeg ──────────────────────────────────────────────────
    av_frame_free(&frame);
    av_packet_free(&pkt);
    swr_free(&swr);
    av_channel_layout_uninit(&outLayout);
    avcodec_free_context(&decCtx);
    avformat_close_input(&fmtCtx);

    // ── 7. Copy to juce::AudioBuffer ────────────────────────────────────────
    if (channels[0].empty()) {
        WFM_LOG("FFmpeg: decoded zero samples from %s", filePath.c_str());
        return false;
    }

    const int numSamples = static_cast<int>(channels[0].size());
    outBuffer.setSize(numCh, numSamples);
    for (int c = 0; c < numCh; ++c) {
        std::memcpy(outBuffer.getWritePointer(c),
                    channels[static_cast<size_t>(c)].data(),
                    static_cast<size_t>(numSamples) * sizeof(float));
    }
    outSampleRate  = srcRate;
    outNumChannels = numCh;

    WFM_LOG("FFmpeg decoded: %d ch, %d samples, %d Hz from %s",
            numCh, numSamples, srcRate, filePath.c_str());
    return true;
}

} // anon


// ══════════════════════════════════════════════════════════════════════════════
//  WaveformMipmap
// ══════════════════════════════════════════════════════════════════════════════

// ── computeSourceHash ───────────────────────────────────────────────────────
uint64_t WaveformMipmap::computeSourceHash(const juce::File& sourceFile)
{
    if (!sourceFile.existsAsFile()) return 0;

    juce::FileInputStream stream(sourceFile);
    if (!stream.openedOk()) return 0;

    // Hash first 64 KB of the file
    uint8_t buf[65536];
    int bytesRead = stream.read(buf, static_cast<int>(sizeof(buf)));
    uint64_t h = fnv1a(buf, static_cast<size_t>(std::max(0, bytesRead)));

    // Mix in file size
    h = fnv1aMixU64(static_cast<uint64_t>(sourceFile.getSize()), h);

    // Mix in last-modified time (milliseconds since epoch)
    h = fnv1aMixU64(
        static_cast<uint64_t>(sourceFile.getLastModificationTime().toMilliseconds()), h);

    return h;
}

// ── computeLevel ────────────────────────────────────────────────────────────
void WaveformMipmap::computeLevel(const juce::AudioBuffer<float>& buffer, int levelIdx)
{
    auto& lv = levels_[levelIdx];
    lv.samplesPerPoint = kReductionFactors[levelIdx];
    lv.numPoints = static_cast<int>(
        (totalSamples_ + lv.samplesPerPoint - 1) / lv.samplesPerPoint);

    const size_t dataSize =
        static_cast<size_t>(numChannels_) * lv.numPoints * kValuesPerPoint;
    lv.data.resize(dataSize, 0.0f);

    for (int ch = 0; ch < numChannels_; ++ch) {
        const float* raw = buffer.getReadPointer(ch);
        const int chOff = ch * lv.numPoints * kValuesPerPoint;

        for (int p = 0; p < lv.numPoints; ++p) {
            const int64_t wStart = static_cast<int64_t>(p) * lv.samplesPerPoint;
            const int64_t wEnd   = std::min(wStart + lv.samplesPerPoint, totalSamples_);
            const int wSize = static_cast<int>(wEnd - wStart);
            if (wSize <= 0) continue;

            float mn = raw[wStart];
            float mx = raw[wStart];
            double sq = 0.0;

            for (int64_t s = wStart; s < wEnd; ++s) {
                const float v = raw[s];
                if (v < mn) mn = v;
                if (v > mx) mx = v;
                sq += static_cast<double>(v) * v;
            }

            const int idx = chOff + p * kValuesPerPoint;
            lv.data[idx]     = mn;
            lv.data[idx + 1] = mx;
            lv.data[idx + 2] = static_cast<float>(std::sqrt(sq / wSize));
        }
    }
}

// ── selectLevel ─────────────────────────────────────────────────────────────
int WaveformMipmap::selectLevel(double samplesPerPixel) const
{
    // Pick the coarsest level with at least 4 points per pixel. A column also
    // takes in the points straddling its edges, so one point per pixel would
    // smear each column over up to three and blur the detail away.
    // Levels are sorted ascending [4, 16, 64, 256, 1024, 4096].
    int best = 0;
    for (int i = 0; i < kNumLevels; ++i) {
        if (static_cast<double>(kReductionFactors[i]) * 4.0 <= samplesPerPixel)
            best = i;
        else
            break;
    }
    return best;
}

// ── generate (mode 1: in-memory buffer) ─────────────────────────────────────
bool WaveformMipmap::generate(const juce::AudioBuffer<float>& buffer, int sampleRate)
{
    const int ns = buffer.getNumSamples();
    const int nc = buffer.getNumChannels();
    if (ns == 0 || nc == 0) return false;

#ifdef XLETH_DEBUG
    auto t0 = std::chrono::steady_clock::now();
    WFM_LOG("generate start: %d ch, %d samples, %d Hz", nc, ns, sampleRate);
#endif

    numChannels_  = nc;
    sampleRate_   = sampleRate;
    totalSamples_ = ns;

    for (int i = 0; i < kNumLevels; ++i)
        computeLevel(buffer, i);

    ready_.store(true, std::memory_order_release);

#ifdef XLETH_DEBUG
    auto t1 = std::chrono::steady_clock::now();
    WFM_LOG("generate complete: %.1f ms",
            std::chrono::duration<double, std::milli>(t1 - t0).count());
#endif
    return true;
}

// ── generateFromFile (mode 2: audio file on disk) ───────────────────────────
bool WaveformMipmap::generateFromFile(const juce::File& audioFile)
{
    generationFailed_.store(false, std::memory_order_release);

    if (!audioFile.existsAsFile()) {
        generationFailed_.store(true, std::memory_order_release);
        return false;
    }

#ifdef XLETH_DEBUG
    WFM_LOG("generateFromFile start: %s", audioFile.getFileName().toRawUTF8());
    auto t0 = std::chrono::steady_clock::now();
#endif

    juce::AudioBuffer<float> buf;
    int sr = 0;

    // ── Try JUCE AudioFormatManager first (WAV/AIFF/FLAC/OGG/MP3) ────────
    juce::AudioFormatManager fmtMgr;
    fmtMgr.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader(fmtMgr.createReaderFor(audioFile));
    if (reader) {
        const int nc = static_cast<int>(reader->numChannels);
        const int ns = static_cast<int>(reader->lengthInSamples);
        sr = static_cast<int>(reader->sampleRate);
        if (ns == 0 || nc == 0) {
            generationFailed_.store(true, std::memory_order_release);
            return false;
        }
        buf.setSize(nc, ns);
        reader->read(&buf, 0, ns, 0, true, true);
        reader.reset(); // close file handle
    } else {
        // ── FFmpeg fallback (MP4/MKV/MOV/WebM/AVI etc.) ──────────────────
        WFM_LOG("generateFromFile: JUCE unsupported, trying FFmpeg: %s",
                audioFile.getFileName().toRawUTF8());

        int nc = 0;
        if (!decodeAudioWithFFmpeg(audioFile.getFullPathName().toStdString(),
                                   buf, sr, nc)) {
            WFM_LOG("generateFromFile: FFmpeg also failed: %s",
                    audioFile.getFileName().toRawUTF8());
            generationFailed_.store(true, std::memory_order_release);
            return false;
        }
    }

    // ── Delegate to generate() — single codepath for mipmap computation ──
    if (!generate(buf, sr)) {
        generationFailed_.store(true, std::memory_order_release);
        return false;
    }

    // No source buffer: buf is stack-local (mode 2 has no raw samples).
    sourceHash_   = computeSourceHash(audioFile);

#ifdef XLETH_DEBUG
    auto t1 = std::chrono::steady_clock::now();
    WFM_LOG("generateFromFile complete: %s — %.1f ms",
            audioFile.getFileName().toRawUTF8(),
            std::chrono::duration<double, std::milli>(t1 - t0).count());
#endif
    return true;
}


// ══════════════════════════════════════════════════════════════════════════════
//  .xlpeak file I/O
//
//  Binary, little-endian (native on Windows x64).
//
//  Header (40 bytes):
//    magic        4   "XLPK"
//    version      2   uint16  (1)
//    numChannels  2   uint16
//    sampleRate   4   uint32
//    totalSamples 8   uint64
//    sourceHash   8   uint64
//    numLevels    2   uint16
//    reserved    10   zeros
//
//  Per-level descriptor (12 bytes × numLevels):
//    samplesPerPoint  4  uint32
//    numPoints        4  uint32
//    dataOffset       4  uint32  (byte offset from file start)
//
//  Level data: (min,max,rms triples × numPoints × numChannels)
//    version 1: float32  (4 B/value)
//    version 2: binary16 (2 B/value) — written since 2026-11. Peaks are display
//               data; half precision keeps ~3.3 significant digits and the full
//               ±65504 range (overs above 0 dBFS stay visible), and halves the
//               file: a 22-minute stereo episode's peaks went 417 MB -> ~210 MB.
//               Version 1 files still load (and are rewritten as v2 only when
//               the source changes and the peaks regenerate).
// ══════════════════════════════════════════════════════════════════════════════

static constexpr int kHeaderSize = 40;
static constexpr int kLevelDescSize = 12;
static constexpr uint16_t kPeakFileVersion = 2;

// IEEE 754 binary16 <-> binary32, round-to-nearest-even. Exact for every half
// value; NaN stays NaN, ±inf stays ±inf, tiny values flush through subnormals.
static inline uint16_t floatToHalf(float f)
{
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    const uint32_t absx = x & 0x7FFFFFFFu;
    if (absx >= 0x7F800000u)                                   // inf / NaN
        return static_cast<uint16_t>(sign | 0x7C00u | (absx > 0x7F800000u ? 0x0200u : 0u));
    if (absx >= 0x477FF000u)                                   // rounds past 65504
        return static_cast<uint16_t>(sign | 0x7C00u);
    if (absx < 0x38800000u) {                                  // half subnormal / zero
        if (absx < 0x33000000u) return static_cast<uint16_t>(sign);   // < 2^-25 → 0
        const uint32_t mant  = (absx & 0x007FFFFFu) | 0x00800000u;
        const int      shift = 113 - static_cast<int>(absx >> 23) + 13;   // 14..24
        uint32_t half = mant >> shift;
        const uint32_t rem   = mant & ((1u << shift) - 1u);
        const uint32_t halfway = 1u << (shift - 1);
        if (rem > halfway || (rem == halfway && (half & 1u))) ++half;
        return static_cast<uint16_t>(sign | half);
    }
    uint32_t half = ((absx - 0x38000000u) >> 13);              // rebias 127 → 15
    const uint32_t rem = absx & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (half & 1u))) ++half;
    return static_cast<uint16_t>(sign | half);
}

static inline float halfToFloat(uint16_t h)
{
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    uint32_t x;
    if (exp == 0) {
        if (mant == 0) {
            x = sign;
        } else {                                                // subnormal → normal
            int e = -1;
            do { ++e; mant <<= 1; } while ((mant & 0x400u) == 0);
            x = sign | (static_cast<uint32_t>(127 - 15 - e) << 23) | ((mant & 0x3FFu) << 13);
        }
    } else if (exp == 31) {
        x = sign | 0x7F800000u | (mant << 13);
    } else {
        x = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }
    float f;
    std::memcpy(&f, &x, 4);
    return f;
}

bool WaveformMipmap::saveToFile(const juce::File& peakFile) const
{
    if (!ready_.load(std::memory_order_acquire)) return false;

    // Write to a private sibling, then swap it in.  Several threads can be
    // asked to persist the same source's peaks at once (a synchronous
    // getFilePeaks alongside a background generation); writing straight to
    // peakFile let them delete and truncate each other's stream, leaving
    // either a short file or a header-only stub that the next loadFromFile
    // rejected as corrupt.  A rename makes the loser harmless: readers see
    // either the old file or a whole new one, never a half-written one.
    const juce::File tmpFile = peakFile.getSiblingFile(
        peakFile.getFileName() + "." + juce::Uuid().toDashedString() + ".tmp");

    bool writeOk = false;
    {
        juce::FileOutputStream out(tmpFile);
        if (!out.openedOk()) {
            WFM_LOG("saveToFile: cannot open %s", tmpFile.getFullPathName().toRawUTF8());
            return false;
        }
        out.setPosition(0);
        out.truncate();

        // ── Header (40 bytes) ────────────────────────────────────────────────
        out.write("XLPK", 4);

        uint16_t version = kPeakFileVersion;
        out.write(&version, 2);

        uint16_t nc = static_cast<uint16_t>(numChannels_);
        out.write(&nc, 2);

        uint32_t sr = static_cast<uint32_t>(sampleRate_);
        out.write(&sr, 4);

        uint64_t ts = static_cast<uint64_t>(totalSamples_);
        out.write(&ts, 8);

        out.write(&sourceHash_, 8);

        uint16_t nl = static_cast<uint16_t>(kNumLevels);
        out.write(&nl, 2);

        uint8_t reserved[10] = {};
        out.write(reserved, 10);

        // ── Level descriptors (12 bytes each) ─────────────────────────────────
        uint32_t dataOff = static_cast<uint32_t>(kHeaderSize + kNumLevels * kLevelDescSize);
        for (int i = 0; i < kNumLevels; ++i) {
            uint32_t spp = static_cast<uint32_t>(levels_[i].samplesPerPoint);
            uint32_t np  = static_cast<uint32_t>(levels_[i].numPoints);
            out.write(&spp, 4);
            out.write(&np, 4);
            out.write(&dataOff, 4);
            dataOff += static_cast<uint32_t>(levels_[i].data.size() * sizeof(uint16_t));
        }

        // ── Level data (binary16, converted in bounded chunks) ───────────────
        std::vector<uint16_t> chunk;
        constexpr size_t kChunkValues = 1u << 16;
        for (int i = 0; i < kNumLevels; ++i) {
            const std::vector<float>& src = levels_[i].data;
            for (size_t pos = 0; pos < src.size(); pos += kChunkValues) {
                const size_t n = std::min(kChunkValues, src.size() - pos);
                chunk.resize(n);
                for (size_t k = 0; k < n; ++k) chunk[k] = floatToHalf(src[pos + k]);
                out.write(chunk.data(), n * sizeof(uint16_t));
            }
        }

        writeOk = out.getStatus().wasOk();
    } // closes the stream — the handle must be gone before delete or rename

    if (!writeOk) {
        WFM_LOG("saveToFile: %s — FAILED (write error, %lld bytes)",
                peakFile.getFileName().toRawUTF8(),
                (long long)tmpFile.getSize());
        tmpFile.deleteFile();
        return false;
    }

    if (!tmpFile.replaceFileIn(peakFile)) {
        WFM_LOG("saveToFile: %s — FAILED (cannot replace)",
                peakFile.getFileName().toRawUTF8());
        tmpFile.deleteFile();
        return false;
    }

    WFM_LOG("saveToFile: %s — OK (%lld bytes)",
            peakFile.getFileName().toRawUTF8(),
            (long long)peakFile.getSize());
    return true;
}

bool WaveformMipmap::loadFromFile(const juce::File& peakFile, uint64_t expectedHash)
{
    uint16_t version  = 0;
    int64_t  fileSize = 0;
    // The stream lives only inside this lambda so its handle is closed before
    // the one-time v1 -> v2 rewrite below replaces the file.
    const bool loaded = [&]() -> bool {
    juce::FileInputStream in(peakFile);
    if (!in.openedOk()) return false;

    // ── Header ───────────────────────────────────────────────────────────
    char magic[4];
    if (in.read(magic, 4) != 4 || std::memcmp(magic, "XLPK", 4) != 0) return false;

    if (in.read(&version, 2) != 2 || (version != 1 && version != kPeakFileVersion)) return false;
    const size_t valueBytes = (version == 1) ? sizeof(float) : sizeof(uint16_t);

    uint16_t nc;  in.read(&nc, 2);
    uint32_t sr;  in.read(&sr, 4);
    uint64_t ts;  in.read(&ts, 8);
    uint64_t hash; in.read(&hash, 8);

    if (hash != expectedHash) {
        WFM_LOG("loadFromFile: hash mismatch — regenerating");
        return false;
    }

    uint16_t nl;  in.read(&nl, 2);
    if (nl != kNumLevels) return false;

    // Skip reserved
    in.setPosition(kHeaderSize);

    if (nc == 0 || ts == 0) return false;

    numChannels_  = nc;
    sampleRate_   = static_cast<int>(sr);
    totalSamples_ = static_cast<int64_t>(ts);
    sourceHash_   = hash;

    // ── Level descriptors ────────────────────────────────────────────────
    struct Desc { uint32_t spp, np, off; };
    Desc descs[kNumLevels];
    for (int i = 0; i < kNumLevels; ++i) {
        in.read(&descs[i].spp, 4);
        in.read(&descs[i].np, 4);
        in.read(&descs[i].off, 4);
    }

    // ── Level data ───────────────────────────────────────────────────────
    fileSize = peakFile.getSize();

    for (int i = 0; i < kNumLevels; ++i) {
        const size_t count =
            static_cast<size_t>(numChannels_) * descs[i].np * kValuesPerPoint;
        const size_t byteCount = count * valueBytes;

        // Basic bounds check to reject corrupt files (everything below indexes by int)
        if (static_cast<int>(descs[i].spp) != kReductionFactors[i]
            || count > static_cast<size_t>(std::numeric_limits<int>::max())
            || static_cast<int64_t>(descs[i].off) + static_cast<int64_t>(byteCount) > fileSize) {
            WFM_LOG("loadFromFile: data overflow at level %d — corrupt file", i);
            return false;
        }

        levels_[i].samplesPerPoint = static_cast<int>(descs[i].spp);
        levels_[i].numPoints       = static_cast<int>(descs[i].np);
        levels_[i].data.resize(count);
        in.setPosition(static_cast<int64_t>(descs[i].off));
        if (version == 1) {
            if (in.read(levels_[i].data.data(), static_cast<int>(byteCount))
                    != static_cast<int>(byteCount))
                return false;
        } else {
            std::vector<uint16_t> chunk;
            constexpr size_t kChunkValues = 1u << 16;
            for (size_t pos = 0; pos < count; pos += kChunkValues) {
                const size_t n = std::min(kChunkValues, count - pos);
                chunk.resize(n);
                const int want = static_cast<int>(n * sizeof(uint16_t));
                if (in.read(chunk.data(), want) != want) return false;
                for (size_t k = 0; k < n; ++k) levels_[i].data[pos + k] = halfToFloat(chunk[k]);
            }
        }
    }

    ready_.store(true, std::memory_order_release);

    WFM_LOG("loadFromFile: %s — %d ch, %lld samples (v%u)",
            peakFile.getFileName().toRawUTF8(), numChannels_, (long long)totalSamples_,
            static_cast<unsigned>(version));

    return true;
    }();
    if (!loaded) return false;

    // One-time upgrade: a v1 (float32) file is rewritten as v2 (half the size).
    // saveToFile is atomic (temp + rename), so a concurrent reader sees either
    // file whole; a failed rewrite just leaves the valid v1 file in place.
    if (version == 1) {
        const int64_t before = fileSize;
        if (saveToFile(peakFile))
            WFM_LOG("loadFromFile: upgraded %s v1 -> v2 (%lld -> %lld bytes)",
                    peakFile.getFileName().toRawUTF8(), (long long)before,
                    (long long)peakFile.getSize());
    }
    return true;
}


// ══════════════════════════════════════════════════════════════════════════════
//  Queries
// ══════════════════════════════════════════════════════════════════════════════

int WaveformMipmap::getPeaks(int channel, int64_t startSample, int64_t endSample,
                              int targetPixels, float* outBuffer, int outBufferSize,
                              bool& needsRawSamples) const
{
    needsRawSamples = false;
    if (!ready_.load(std::memory_order_acquire)) return 0;
    if (channel < 0 || channel >= numChannels_) return 0;
    if (startSample >= endSample || targetPixels <= 0) return 0;

    startSample = std::max(startSample, int64_t(0));
    endSample   = std::min(endSample, totalSamples_);
    if (startSample >= endSample) return 0;

    const double spp = static_cast<double>(endSample - startSample) / targetPixels;

    if (spp < static_cast<double>(kReductionFactors[0]))
        needsRawSamples = true;

    const int maxCols = outBufferSize / kValuesPerPoint;
    const int numCols = std::min(targetPixels, maxCols);

    // Close zoom: level 0 is coarser than the columns asked for, so read the
    // samples. The length check covers an .xlpeak made at another sample rate.
    if (spp < 4.0 * kReductionFactors[0] && sourceBuffer_
        && sourceBuffer_->getNumSamples() == totalSamples_
        && channel < sourceBuffer_->getNumChannels()) {
        const float* src = sourceBuffer_->getReadPointer(channel);
        for (int col = 0; col < numCols; ++col) {
            const int64_t s0 = std::min(endSample - 1,
                startSample + static_cast<int64_t>(col * spp));
            const int64_t s1 = std::min(endSample, std::max(s0 + 1,
                startSample + static_cast<int64_t>((col + 1) * spp)));
            float mn = src[s0], mx = src[s0];
            double sq = 0.0;
            for (int64_t s = s0; s < s1; ++s) {
                mn = std::min(mn, src[s]);
                mx = std::max(mx, src[s]);
                sq += static_cast<double>(src[s]) * src[s];
            }
            outBuffer[col * 3]     = mn;
            outBuffer[col * 3 + 1] = mx;
            outBuffer[col * 3 + 2] = static_cast<float>(std::sqrt(sq / static_cast<double>(s1 - s0)));
        }
        return numCols;
    }

    const int li = selectLevel(spp);
    const auto& lv = levels_[li];
    const int chOff = channel * lv.numPoints * kValuesPerPoint;

    for (int col = 0; col < numCols; ++col) {
        const double colStartD = startSample + col * spp;
        const double colEndD   = startSample + (col + 1) * spp;

        int ptStart = static_cast<int>(colStartD / lv.samplesPerPoint);
        int ptEnd   = static_cast<int>(std::ceil(colEndD / lv.samplesPerPoint));
        ptStart = std::max(0, std::min(ptStart, lv.numPoints));
        ptEnd   = std::max(ptStart, std::min(ptEnd, lv.numPoints));

        if (ptStart >= ptEnd) {
            outBuffer[col * 3]     = 0.0f;
            outBuffer[col * 3 + 1] = 0.0f;
            outBuffer[col * 3 + 2] = 0.0f;
            continue;
        }

        const int i0 = chOff + ptStart * kValuesPerPoint;
        float cMin = lv.data[i0];
        float cMax = lv.data[i0 + 1];
        double wRmsSq = 0.0;
        int64_t wTotal = 0;

        for (int pt = ptStart; pt < ptEnd; ++pt) {
            const int idx = chOff + pt * kValuesPerPoint;
            if (lv.data[idx]     < cMin) cMin = lv.data[idx];
            if (lv.data[idx + 1] > cMax) cMax = lv.data[idx + 1];

            // Weight RMS by actual sample count in this point
            const int64_t pStart = static_cast<int64_t>(pt) * lv.samplesPerPoint;
            const int64_t pEnd   = std::min(pStart + lv.samplesPerPoint, totalSamples_);
            const int w = static_cast<int>(pEnd - pStart);
            wRmsSq += static_cast<double>(lv.data[idx + 2]) * lv.data[idx + 2] * w;
            wTotal += w;
        }

        outBuffer[col * 3]     = cMin;
        outBuffer[col * 3 + 1] = cMax;
        outBuffer[col * 3 + 2] = wTotal > 0
            ? static_cast<float>(std::sqrt(wRmsSq / wTotal))
            : 0.0f;
    }

    return numCols;
}

int WaveformMipmap::getRawSamples(int channel, int64_t startSample, int64_t endSample,
                                   float* outBuffer, int outBufferSize) const
{
    if (!sourceBuffer_ || !ready_.load(std::memory_order_acquire)) return 0;
    // numChannels_ and totalSamples_ can come from a peak file; the buffer is the truth.
    if (channel < 0 || channel >= std::min(numChannels_, sourceBuffer_->getNumChannels())) return 0;

    startSample = std::max(startSample, int64_t(0));
    endSample   = std::min({ endSample, totalSamples_, int64_t(sourceBuffer_->getNumSamples()) });
    if (startSample >= endSample) return 0;

    const int count = std::min(static_cast<int>(endSample - startSample), outBufferSize);
    const float* src = sourceBuffer_->getReadPointer(channel);   // shared: cannot be freed under us
    std::memcpy(outBuffer, src + startSample,
                static_cast<size_t>(count) * sizeof(float));
    return count;
}


// ══════════════════════════════════════════════════════════════════════════════
//  WaveformMipmapCache
// ══════════════════════════════════════════════════════════════════════════════

WaveformMipmapCache::Ptr WaveformMipmapCache::get(const std::string& key) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cache_.find(key);
    if (it == cache_.end()) return nullptr;
    if (!it->second->isReady()) return nullptr;
    return it->second;
}

void WaveformMipmapCache::insert(const std::string& key, Ptr mipmap)
{
    if (!mipmap) return;
    std::lock_guard<std::mutex> lock(mutex_);
    cache_[key] = std::move(mipmap);
}

void WaveformMipmapCache::generateFromBuffer(
    const std::string& key,
    std::shared_ptr<const juce::AudioBuffer<float>> buffer,
    int sampleRate,
    const juce::File& sourceFile,
    bool saveXlpeak)
{
    if (!buffer || buffer->getNumSamples() == 0) return;

    Ptr mm;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cache_.count(key)) return; // already exists or being generated
        mm = std::make_shared<WaveformMipmap>();
        cache_[key] = mm;
    }

    // Capture by value for the background thread. `mm` is a strong reference:
    // the thread outlives any remove()/clear() of this key. So is `buffer`:
    // the SampleBank may unload the sample while this runs.
    juce::File srcCopy = sourceFile;

    std::thread([mm, buffer, sampleRate, srcCopy, saveXlpeak]() {
        // Set before loadFromFile/generate publish the mipmap as ready.
        mm->setSourceBuffer(buffer);

        // Try loading existing .xlpeak first (skip for time-slice loads)
        if (saveXlpeak && srcCopy.existsAsFile()) {
            juce::File pf(srcCopy.getFullPathName() + ".xlpeak");
            uint64_t h = WaveformMipmap::computeSourceHash(srcCopy);
            if (pf.existsAsFile() && mm->loadFromFile(pf, h)) {
                WFM_LOG("loaded from cache: %s", pf.getFileName().toRawUTF8());
                return;
            }
        }

        // Generate from the in-memory buffer
        mm->generate(*buffer, sampleRate);

        // Persist to .xlpeak for next time
        if (saveXlpeak && srcCopy.existsAsFile()) {
            uint64_t h = WaveformMipmap::computeSourceHash(srcCopy);
            mm->setSourceHash(h);
            juce::File pf(srcCopy.getFullPathName() + ".xlpeak");
            mm->saveToFile(pf);
        }
    }).detach();
}

void WaveformMipmapCache::generateFromFile(
    const std::string& key,
    const juce::File& audioFile)
{
    if (!audioFile.existsAsFile()) return;

    Ptr mm;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cache_.count(key)) return;
        mm = std::make_shared<WaveformMipmap>();
        cache_[key] = mm;
    }

    juce::File fileCopy = audioFile;

    // `mm` is captured as a strong reference — see generateFromBuffer.
    std::thread([mm, fileCopy]() {
        juce::File pf(fileCopy.getFullPathName() + ".xlpeak");
        uint64_t h = WaveformMipmap::computeSourceHash(fileCopy);

        // Try loading existing .xlpeak first
        if (pf.existsAsFile() && mm->loadFromFile(pf, h)) {
            WFM_LOG("loaded from cache: %s", pf.getFileName().toRawUTF8());
            return;
        }

        if (mm->generateFromFile(fileCopy)) {
            mm->saveToFile(pf);
        }
    }).detach();
}

void WaveformMipmapCache::remove(const std::string& key)
{
    std::lock_guard<std::mutex> lock(mutex_);
    cache_.erase(key);
}

void WaveformMipmapCache::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    cache_.clear();
}

std::size_t WaveformMipmapCache::size() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return cache_.size();
}
