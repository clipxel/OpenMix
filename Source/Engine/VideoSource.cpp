#include "VideoSource.h"

extern "C"
{
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
}

namespace om
{

namespace
{
    // The FFmpeg functions the video needs, looked up by name in the shipped libraries
    // (the same files the audio decoder loads, plus the scaler).
    struct Api
    {
        juce::DynamicLibrary util, resample, scale, codec, format;
        bool ok = false;

        decltype (&av_log_set_level) log_set_level = nullptr;
        decltype (&av_frame_alloc) frame_alloc = nullptr;
        decltype (&av_frame_free) frame_free = nullptr;
        decltype (&av_frame_unref) frame_unref = nullptr;
        decltype (&av_pix_fmt_desc_get) pix_desc = nullptr;

        decltype (&sws_getCachedContext) sws_get = nullptr;
        decltype (&sws_scale) sws_scale_ = nullptr;
        decltype (&sws_freeContext) sws_free = nullptr;

        decltype (&avcodec_find_decoder) find_decoder = nullptr;
        decltype (&avcodec_alloc_context3) codec_alloc = nullptr;
        decltype (&avcodec_free_context) codec_free = nullptr;
        decltype (&avcodec_parameters_to_context) params_to_context = nullptr;
        decltype (&avcodec_open2) codec_open = nullptr;
        decltype (&avcodec_send_packet) send_packet = nullptr;
        decltype (&avcodec_receive_frame) receive_frame = nullptr;
        decltype (&avcodec_flush_buffers) flush_buffers = nullptr;
        decltype (&av_packet_alloc) packet_alloc = nullptr;
        decltype (&av_packet_free) packet_free = nullptr;
        decltype (&av_packet_unref) packet_unref = nullptr;

        decltype (&avformat_open_input) open_input = nullptr;
        decltype (&avformat_find_stream_info) find_stream_info = nullptr;
        decltype (&avformat_close_input) close_input = nullptr;
        decltype (&av_read_frame) read_frame = nullptr;
        decltype (&av_seek_frame) seek_frame = nullptr;

        static juce::String fileName (const char* base, int major)
        {
           #if JUCE_WINDOWS
            return juce::String (base) + "-" + juce::String (major) + ".dll";
           #elif JUCE_MAC
            return "lib" + juce::String (base) + "." + juce::String (major) + ".dylib";
           #else
            return "lib" + juce::String (base) + ".so." + juce::String (major);
           #endif
        }

        Api()
        {
            juce::Array<juce::File> dirs;
            const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
           #if JUCE_MAC
            dirs.add (juce::File::getSpecialLocation (juce::File::currentApplicationFile).getChildFile ("Contents/Frameworks"));
           #elif JUCE_LINUX
            dirs.add (exe.getParentDirectory().getSiblingFile ("share").getChildFile ("openmix"));
           #endif
            dirs.add (exe.getParentDirectory());

            for (const auto& dir : dirs)
            {
                const auto u = dir.getChildFile (fileName ("avutil", LIBAVUTIL_VERSION_MAJOR));
                const auto s = dir.getChildFile (fileName ("swscale", LIBSWSCALE_VERSION_MAJOR));
                if (! u.existsAsFile() || ! s.existsAsFile()) continue;
                // In dependency order, by full path: each one finds the ones before it already loaded.
                if (util.open (u.getFullPathName())
                    && resample.open (dir.getChildFile (fileName ("swresample", LIBSWRESAMPLE_VERSION_MAJOR)).getFullPathName())
                    && scale.open (s.getFullPathName())
                    && codec.open (dir.getChildFile (fileName ("avcodec", LIBAVCODEC_VERSION_MAJOR)).getFullPathName())
                    && format.open (dir.getChildFile (fileName ("avformat", LIBAVFORMAT_VERSION_MAJOR)).getFullPathName()))
                    break;
                format.close(); codec.close(); scale.close(); resample.close(); util.close();
            }
            if (format.getNativeHandle() == nullptr) return;

            bool all = true;
            auto get = [&all] (juce::DynamicLibrary& lib, auto& fn, const char* name)
            {
                fn = reinterpret_cast<std::remove_reference_t<decltype (fn)>> (lib.getFunction (name));
                all = all && fn != nullptr;
            };
            get (util, log_set_level, "av_log_set_level");
            get (util, frame_alloc, "av_frame_alloc");
            get (util, frame_free, "av_frame_free");
            get (util, frame_unref, "av_frame_unref");
            get (util, pix_desc, "av_pix_fmt_desc_get");
            get (scale, sws_get, "sws_getCachedContext");
            get (scale, sws_scale_, "sws_scale");
            get (scale, sws_free, "sws_freeContext");
            get (codec, find_decoder, "avcodec_find_decoder");
            get (codec, codec_alloc, "avcodec_alloc_context3");
            get (codec, codec_free, "avcodec_free_context");
            get (codec, params_to_context, "avcodec_parameters_to_context");
            get (codec, codec_open, "avcodec_open2");
            get (codec, send_packet, "avcodec_send_packet");
            get (codec, receive_frame, "avcodec_receive_frame");
            get (codec, flush_buffers, "avcodec_flush_buffers");
            get (codec, packet_alloc, "av_packet_alloc");
            get (codec, packet_free, "av_packet_free");
            get (codec, packet_unref, "av_packet_unref");
            get (format, open_input, "avformat_open_input");
            get (format, find_stream_info, "avformat_find_stream_info");
            get (format, close_input, "avformat_close_input");
            get (format, read_frame, "av_read_frame");
            get (format, seek_frame, "av_seek_frame");
            ok = all;
            if (ok) log_set_level (AV_LOG_QUIET);
        }
    };

    Api& api()
    {
        static Api a;
        return a;
    }

    // The picture stream of a file: a real video, never an audio file's cover art.
    int videoStream (Api& f, AVFormatContext* fmt, const AVCodec** codec)
    {
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
        {
            const auto* s = fmt->streams[i];
            if (s->codecpar->codec_type != AVMEDIA_TYPE_VIDEO || (s->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
                continue;
            if (s->codecpar->width <= 0 || s->codecpar->height <= 0) continue;
            if (const auto* c = f.find_decoder (s->codecpar->codec_id))
            {
                if (codec != nullptr) *codec = c;
                return (int) i;
            }
        }
        return -1;
    }
}

//==============================================================================
struct VideoSource::Impl : juce::Thread
{
    Api& f;
    juce::File file;
    Clock clock;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* ctx = nullptr;
    SwsContext* sws = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* cur = nullptr;      // the frame on screen (or about to be)
    AVFrame* ahead = nullptr;    // the next one, decoded early
    int stream = -1;
    double timeBase = 0.0, startOffset = 0.0, length = 0.0, frameStep = 1.0 / 25.0;
    int outW = 0, outH = 0;

    bool started = false, haveCur = false, haveAhead = false, draining = false, eof = false, catchingUp = false;
    double curTs = -1.0, aheadTs = -1.0, seekTarget = -1.0, lastTs = -1.0, seekBackoff = 0.0;
    bool aheadShown = false;
    std::atomic<bool> hasAlpha { false };

    std::array<juce::Image, 3> pool;
    mutable juce::SpinLock lock;
    juce::Image published;
    std::atomic<juce::uint32> count { 0 };

    // PNG and JPEG are read by JUCE (with their transparency); everything else by FFmpeg.
    static bool isStill (const juce::File& f)        { return f.hasFileExtension ("png;jpg;jpeg"); }

    bool openStill (int maxW, int maxH)
    {
        auto img = juce::ImageFileFormat::loadFrom (file);
        if (! img.isValid()) return false;
        const double fit = juce::jmin (1.0, (double) maxW / img.getWidth(), (double) maxH / img.getHeight());
        outW = juce::jmax (2, juce::roundToInt (img.getWidth() * fit) & ~1);
        outH = juce::jmax (2, juce::roundToInt (img.getHeight() * fit) & ~1);
        hasAlpha = img.hasAlphaChannel();
        img = img.convertedToFormat (juce::Image::ARGB).rescaled (outW, outH, juce::Graphics::highResamplingQuality);
        published = img;
        count = 1;
        return true;
    }

    Impl (Api& a, juce::File fileIn, Clock c) : juce::Thread ("OpenMix video"), f (a), file (std::move (fileIn)), clock (std::move (c)) {}

    ~Impl() override
    {
        stopThread (3000);
        if (sws != nullptr) f.sws_free (sws);
        if (cur != nullptr) f.frame_free (&cur);
        if (ahead != nullptr) f.frame_free (&ahead);
        if (packet != nullptr) f.packet_free (&packet);
        if (ctx != nullptr) f.codec_free (&ctx);
        if (fmt != nullptr) f.close_input (&fmt);
    }

    bool open (int maxW, int maxH)
    {
        if (f.open_input (&fmt, file.getFullPathName().toRawUTF8(), nullptr, nullptr) < 0) { fmt = nullptr; return false; }
        if (f.find_stream_info (fmt, nullptr) < 0) return false;
        const AVCodec* codec = nullptr;
        stream = videoStream (f, fmt, &codec);
        if (stream < 0) return false;

        auto* st = fmt->streams[stream];
        ctx = f.codec_alloc (codec);
        if (ctx == nullptr || f.params_to_context (ctx, st->codecpar) < 0) return false;
        ctx->thread_count = 0;                                 // as many as the computer has
        ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        if (f.codec_open (ctx, codec, nullptr) < 0) return false;

        packet = f.packet_alloc();
        cur = f.frame_alloc();
        ahead = f.frame_alloc();
        if (packet == nullptr || cur == nullptr || ahead == nullptr) return false;

        timeBase = av_q2d (st->time_base);
        // The deck's second 0 is the first sample of the sound: the picture counts from the same moment.
        AVStream* audio = nullptr;
        for (unsigned i = 0; i < fmt->nb_streams; ++i)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) { audio = fmt->streams[i]; break; }
        if (audio != nullptr && audio->start_time != AV_NOPTS_VALUE) startOffset = (double) audio->start_time * av_q2d (audio->time_base);
        else if (fmt->start_time != AV_NOPTS_VALUE)                   startOffset = (double) fmt->start_time / AV_TIME_BASE;
        length = fmt->duration > 0 ? (double) fmt->duration / AV_TIME_BASE : 0.0;
        if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0) frameStep = 1.0 / av_q2d (st->avg_frame_rate);

        // Display size: the pixel shape (DVDs are stretched), then no larger than the output.
        double w = st->codecpar->width, h = st->codecpar->height;
        const auto sar = st->sample_aspect_ratio.num > 0 ? st->sample_aspect_ratio : st->codecpar->sample_aspect_ratio;
        if (sar.num > 0 && sar.den > 0) w *= av_q2d (sar);
        const double fit = juce::jmin (1.0, (double) maxW / w, (double) maxH / h);
        outW = juce::jmax (2, juce::roundToInt (w * fit) & ~1);
        outH = juce::jmax (2, juce::roundToInt (h * fit) & ~1);
        for (auto& img : pool) img = juce::Image (juce::Image::ARGB, outW, outH, true, juce::NativeImageType());
        return true;
    }

    double stampOf (const AVFrame* fr)
    {
        auto pts = fr->best_effort_timestamp;
        if (pts == AV_NOPTS_VALUE) pts = fr->pts;
        const double t = pts == AV_NOPTS_VALUE ? (lastTs < 0 ? 0.0 : lastTs + frameStep) : (double) pts * timeBase - startOffset;
        lastTs = t;
        return t;
    }

    bool decodeNext (AVFrame* out)
    {
        for (;;)
        {
            if (threadShouldExit()) return false;
            const int r = f.receive_frame (ctx, out);
            if (r == 0) return true;
            if (r != AVERROR (EAGAIN)) { eof = true; return false; }
            if (draining) { eof = true; return false; }
            if (f.read_frame (fmt, packet) < 0) { f.send_packet (ctx, nullptr); draining = true; continue; }
            if (packet->stream_index == stream) f.send_packet (ctx, packet);    // a damaged packet is just skipped
            f.packet_unref (packet);
        }
    }

    void seek (double t, double backoff = 0.0)
    {
        seekBackoff = backoff;
        const auto target = (int64_t) ((juce::jmax (0.0, t - backoff) + startOffset) / timeBase);
        if (f.seek_frame (fmt, stream, target, AVSEEK_FLAG_BACKWARD) < 0)
            f.seek_frame (fmt, stream, 0, AVSEEK_FLAG_BACKWARD);
        f.flush_buffers (ctx);
        haveCur = haveAhead = draining = eof = aheadShown = false;
        lastTs = -1.0;
        catchingUp = started = true;
        seekTarget = t;
    }

    void publish (const AVFrame* fr)
    {
        sws = f.sws_get (sws, fr->width, fr->height, (AVPixelFormat) fr->format, outW, outH, AV_PIX_FMT_BGRA,
                         SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (sws == nullptr) return;
        juce::Image* target = nullptr;
        for (auto& img : pool)
            if (img.getReferenceCount() == 1) { target = &img; break; }   // nobody is drawing it
        if (target == nullptr) return;                                     // every one in use: skip this frame
        {
            juce::Image::BitmapData bd (*target, juce::Image::BitmapData::writeOnly);
            uint8_t* dst[4] = { bd.data, nullptr, nullptr, nullptr };
            int lines[4] = { bd.lineStride, 0, 0, 0 };
            f.sws_scale_ (sws, fr->data, fr->linesize, 0, fr->height, dst, lines);
            // Pictures with transparency (PNG, GIF, ProRes 4444, QuickTime Animation…): JUCE images are
            // premultiplied, the scaler's output is not.
            const auto* desc = f.pix_desc ((AVPixelFormat) fr->format);
            hasAlpha = desc != nullptr && (desc->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
            if (hasAlpha)
                for (int y = 0; y < outH; ++y)
                {
                    auto* p = bd.getLinePointer (y);
                    for (int x = 0; x < outW; ++x, p += 4)
                        if (const unsigned a = p[3]; a < 255)
                        {
                            p[0] = (uint8_t) ((p[0] * a + 127) / 255);
                            p[1] = (uint8_t) ((p[1] * a + 127) / 255);
                            p[2] = (uint8_t) ((p[2] * a + 127) / 255);
                        }
                }
        }
        const juce::SpinLock::ScopedLockType sl (lock);
        published = *target;
        ++count;
    }

    void step()
    {
        const double t = juce::jmax (0.0, clock ? clock() : 0.0);
        const double front = haveAhead ? aheadTs : (haveCur ? curTs : -1.0);

        if (! started)                                               seek (t);
        else if (haveCur && t < curTs - 0.08)                        seek (t);     // backwards: loop, cue, scratch
        else if (catchingUp && std::abs (t - seekTarget) > 4.0)      seek (t);     // jumped again meanwhile
        else if (! catchingUp && front >= 0.0 && t > front + 4.0)    seek (t);     // far ahead: faster than decoding there
        else if (eof && ! haveAhead && haveCur && t < curTs - 0.08)  seek (t);

        bool changed = false;
        for (int n = 0; n < 2000 && ! threadShouldExit(); ++n)
        {
            if (! haveAhead)
            {
                if (eof || ! decodeNext (ahead)) break;
                haveAhead = true;
                aheadShown = false;
                aheadTs = stampOf (ahead);
            }
            if (aheadTs > t) break;
            std::swap (cur, ahead);
            curTs = aheadTs;
            haveCur = true;
            haveAhead = false;
            changed = true;
        }
        // Some files (MPEG program streams) land after the moment asked for: start earlier and decode up to it.
        if (catchingUp && ! haveCur && haveAhead && aheadTs > t + frameStep && t - seekBackoff > 0.0)
        {
            seek (t, seekBackoff <= 0.0 ? 0.5 : seekBackoff * 2.0);
            return;
        }
        if (catchingUp && (eof || (haveAhead && aheadTs > t))) catchingUp = false;

        if (changed) publish (cur);
        else if (! haveCur && haveAhead && ! aheadShown) { publish (ahead); aheadShown = true; }   // before the first frame
    }

    void run() override
    {
        while (! threadShouldExit())
        {
            step();
            wait (4);
        }
    }
};

//==============================================================================
bool VideoSource::available()
{
    return api().ok;
}

bool VideoSource::hasVideo (const juce::File& file)
{
    auto& f = api();
    if (Impl::isStill (file)) return false;           // a picture, not a video
    if (! f.ok || ! file.existsAsFile()) return false;
    AVFormatContext* fmt = nullptr;
    if (f.open_input (&fmt, file.getFullPathName().toRawUTF8(), nullptr, nullptr) < 0) return false;
    const bool found = f.find_stream_info (fmt, nullptr) >= 0 && videoStream (f, fmt, nullptr) >= 0;
    f.close_input (&fmt);
    return found;
}

std::unique_ptr<VideoSource> VideoSource::open (const juce::File& file, Clock clock, int maxWidth, int maxHeight)
{
    auto& f = api();
    if (Impl::isStill (file))
    {
        auto still = std::make_unique<Impl> (f, file, std::move (clock));
        if (! still->openStill (juce::jmax (16, maxWidth), juce::jmax (16, maxHeight))) return nullptr;
        return std::unique_ptr<VideoSource> (new VideoSource (std::move (still)));
    }
    if (! f.ok || ! file.existsAsFile()) return nullptr;
    auto impl = std::make_unique<Impl> (f, file, std::move (clock));
    if (! impl->open (juce::jmax (16, maxWidth), juce::jmax (16, maxHeight))) return nullptr;
    impl->startThread();
    return std::unique_ptr<VideoSource> (new VideoSource (std::move (impl)));
}

juce::Image VideoSource::thumbnail (const juce::File& file, int maxWidth, int maxHeight)
{
    auto& f = api();
    if (Impl::isStill (file))
    {
        Impl still (f, file, {});
        return still.openStill (juce::jmax (16, maxWidth), juce::jmax (16, maxHeight)) ? still.published : juce::Image();
    }
    if (! f.ok || ! file.existsAsFile()) return {};
    Impl impl (f, file, {});
    if (! impl.open (juce::jmax (16, maxWidth), juce::jmax (16, maxHeight))) return {};
    if (! impl.decodeNext (impl.ahead)) return {};
    impl.publish (impl.ahead);
    return impl.published.createCopy();
}

VideoSource::VideoSource (std::unique_ptr<Impl> i) : impl (std::move (i)) {}
VideoSource::~VideoSource() = default;

juce::Image VideoSource::frame() const
{
    const juce::SpinLock::ScopedLockType sl (impl->lock);
    return impl->published;
}

juce::uint32 VideoSource::frameCount() const noexcept { return impl->count.load(); }
int VideoSource::width() const noexcept               { return impl->outW; }
int VideoSource::height() const noexcept              { return impl->outH; }
double VideoSource::duration() const noexcept         { return impl->length; }
juce::File VideoSource::file() const                  { return impl->file; }
bool VideoSource::hasAlpha() const noexcept           { return impl->hasAlpha.load(); }

} // namespace om
