#include "FfmpegDecoder.h"
#include "WindowsDecoder.h"

extern "C"
{
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libswresample/swresample.h>
}

namespace om
{

namespace
{
    // The functions OpenMix calls, looked up by name in the shipped libraries.
    struct Api
    {
        juce::DynamicLibrary util, resample, codec, format;
        bool ok = false;

        decltype (&av_log_set_level) log_set_level = nullptr;
        decltype (&av_frame_alloc) frame_alloc = nullptr;
        decltype (&av_frame_free) frame_free = nullptr;
        decltype (&av_frame_unref) frame_unref = nullptr;
        decltype (&av_dict_get) dict_get = nullptr;
        decltype (&av_channel_layout_default) layout_default = nullptr;
        decltype (&av_channel_layout_uninit) layout_uninit = nullptr;
        decltype (&av_channel_layout_copy) layout_copy = nullptr;

        decltype (&swr_alloc_set_opts2) swr_alloc_set_opts2_ = nullptr;
        decltype (&swr_init) swr_init_ = nullptr;
        decltype (&swr_free) swr_free_ = nullptr;
        decltype (&swr_convert) swr_convert_ = nullptr;
        decltype (&swr_get_out_samples) swr_get_out_samples_ = nullptr;

        decltype (&avcodec_alloc_context3) codec_alloc = nullptr;
        decltype (&avcodec_free_context) codec_free = nullptr;
        decltype (&avcodec_parameters_to_context) params_to_context = nullptr;
        decltype (&avcodec_open2) codec_open = nullptr;
        decltype (&avcodec_send_packet) send_packet = nullptr;
        decltype (&avcodec_receive_frame) receive_frame = nullptr;
        decltype (&av_packet_alloc) packet_alloc = nullptr;
        decltype (&av_packet_free) packet_free = nullptr;
        decltype (&av_packet_unref) packet_unref = nullptr;

        decltype (&avformat_open_input) open_input = nullptr;
        decltype (&avformat_find_stream_info) find_stream_info = nullptr;
        decltype (&avformat_close_input) close_input = nullptr;
        decltype (&av_find_best_stream) find_best_stream = nullptr;
        decltype (&av_read_frame) read_frame = nullptr;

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

        static juce::Array<juce::File> folders()
        {
            juce::Array<juce::File> c;
            const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
           #if JUCE_MAC
            c.add (juce::File::getSpecialLocation (juce::File::currentApplicationFile).getChildFile ("Contents/Frameworks"));
           #elif JUCE_LINUX
            c.add (exe.getParentDirectory().getSiblingFile ("share").getChildFile ("openmix"));   // instalar.sh
           #endif
            c.add (exe.getParentDirectory());
            return c;
        }

        Api()
        {
            for (const auto& dir : folders())
            {
                const auto u = dir.getChildFile (fileName ("avutil", LIBAVUTIL_VERSION_MAJOR));
                if (! u.existsAsFile()) continue;
                // In dependency order, by full path: each one finds the ones before it already loaded.
                if (util.open (u.getFullPathName())
                    && resample.open (dir.getChildFile (fileName ("swresample", LIBSWRESAMPLE_VERSION_MAJOR)).getFullPathName())
                    && codec.open (dir.getChildFile (fileName ("avcodec", LIBAVCODEC_VERSION_MAJOR)).getFullPathName())
                    && format.open (dir.getChildFile (fileName ("avformat", LIBAVFORMAT_VERSION_MAJOR)).getFullPathName()))
                    break;
                format.close(); codec.close(); resample.close(); util.close();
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
            get (util, dict_get, "av_dict_get");
            get (util, layout_default, "av_channel_layout_default");
            get (util, layout_uninit, "av_channel_layout_uninit");
            get (util, layout_copy, "av_channel_layout_copy");
            get (resample, swr_alloc_set_opts2_, "swr_alloc_set_opts2");
            get (resample, swr_init_, "swr_init");
            get (resample, swr_free_, "swr_free");
            get (resample, swr_convert_, "swr_convert");
            get (resample, swr_get_out_samples_, "swr_get_out_samples");
            get (codec, codec_alloc, "avcodec_alloc_context3");
            get (codec, codec_free, "avcodec_free_context");
            get (codec, params_to_context, "avcodec_parameters_to_context");
            get (codec, codec_open, "avcodec_open2");
            get (codec, send_packet, "avcodec_send_packet");
            get (codec, receive_frame, "avcodec_receive_frame");
            get (codec, packet_alloc, "av_packet_alloc");
            get (codec, packet_free, "av_packet_free");
            get (codec, packet_unref, "av_packet_unref");
            get (format, open_input, "avformat_open_input");
            get (format, find_stream_info, "avformat_find_stream_info");
            get (format, close_input, "avformat_close_input");
            get (format, find_best_stream, "av_find_best_stream");
            get (format, read_frame, "av_read_frame");
            ok = all;
            if (ok) log_set_level (AV_LOG_QUIET);
        }
    };

    Api& api()
    {
        static Api a;
        return a;
    }

    // An open file: closed and freed however the function returns.
    struct Input
    {
        Api& f;
        AVFormatContext* fmt = nullptr;
        AVCodecContext* ctx = nullptr;
        int stream = -1;

        explicit Input (Api& a) : f (a) {}
        ~Input()
        {
            if (ctx != nullptr) f.codec_free (&ctx);
            if (fmt != nullptr) f.close_input (&fmt);
        }

        bool open (const juce::File& file, bool withDecoder)
        {
            if (f.open_input (&fmt, file.getFullPathName().toRawUTF8(), nullptr, nullptr) < 0) { fmt = nullptr; return false; }
            if (f.find_stream_info (fmt, nullptr) < 0) return false;
            const AVCodec* codec = nullptr;
            stream = f.find_best_stream (fmt, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
            if (stream < 0 || codec == nullptr) return false;
            if (! withDecoder) return true;
            ctx = f.codec_alloc (codec);
            if (ctx == nullptr || f.params_to_context (ctx, fmt->streams[stream]->codecpar) < 0) return false;
            return f.codec_open (ctx, codec, nullptr) >= 0;
        }
    };
}

bool FfmpegDecoder::available()
{
    return api().ok;
}

std::unique_ptr<juce::AudioFormatReader> FfmpegDecoder::open (const juce::File& file)
{
    auto& f = api();
    if (! f.ok || ! file.existsAsFile()) return nullptr;
    Input in (f);
    if (! in.open (file, true)) return nullptr;

    const int inRate = in.ctx->sample_rate;
    if (inRate <= 0) return nullptr;
    // DSD and other very high rates come down to a rate the decks play directly.
    const int outRate = inRate <= 96000 ? inRate : (inRate % 44100 == 0 ? 88200 : 96000);

    std::vector<float> pcm;
    if (in.fmt->duration > 0)
    {
        const double seconds = (double) in.fmt->duration / AV_TIME_BASE;
        if (seconds > 0.0 && seconds < 4.0 * 3600.0)
            pcm.reserve ((size_t) (seconds * outRate * 2.0) + 65536);
    }

    SwrContext* swr = nullptr;
    AVChannelLayout stereo {};
    f.layout_default (&stereo, 2);
    AVPacket* packet = f.packet_alloc();
    AVFrame* frame = f.frame_alloc();
    std::vector<float> chunk;
    bool failed = packet == nullptr || frame == nullptr;

    auto convert = [&] (const AVFrame* fr)          // nullptr: flush what the resampler holds
    {
        if (swr == nullptr)
        {
            if (fr == nullptr) return;
            AVChannelLayout inLayout {};
            if (fr->ch_layout.nb_channels > 0) f.layout_copy (&inLayout, &fr->ch_layout);
            else f.layout_default (&inLayout, juce::jmax (1, in.ctx->ch_layout.nb_channels));
            const int rc = f.swr_alloc_set_opts2_ (&swr, &stereo, AV_SAMPLE_FMT_FLT, outRate,
                                                   &inLayout, (AVSampleFormat) fr->format, fr->sample_rate, 0, nullptr);
            f.layout_uninit (&inLayout);
            if (rc < 0 || swr == nullptr || f.swr_init_ (swr) < 0) { failed = true; return; }
        }
        const int inCount = fr != nullptr ? fr->nb_samples : 0;
        const int room = f.swr_get_out_samples_ (swr, inCount) + 256;
        if (room <= 0) return;
        chunk.resize ((size_t) room * 2);
        auto* out = reinterpret_cast<uint8_t*> (chunk.data());
        const int got = f.swr_convert_ (swr, &out, room,
                                        fr != nullptr ? const_cast<const uint8_t**> (fr->extended_data) : nullptr, inCount);
        if (got > 0) pcm.insert (pcm.end(), chunk.data(), chunk.data() + (size_t) got * 2);
    };

    auto drain = [&]
    {
        while (! failed && f.receive_frame (in.ctx, frame) >= 0)
        {
            convert (frame);
            f.frame_unref (frame);
        }
    };

    while (! failed && f.read_frame (in.fmt, packet) >= 0)
    {
        if (packet->stream_index == in.stream && f.send_packet (in.ctx, packet) >= 0)
            drain();
        f.packet_unref (packet);
    }
    if (! failed)
    {
        f.send_packet (in.ctx, nullptr);      // the decoder's last frames
        drain();
        if (swr != nullptr)
            for (int i = 0; i < 8; ++i)
            {
                const auto before = pcm.size();
                convert (nullptr);
                if (pcm.size() == before) break;
            }
    }

    if (swr != nullptr) f.swr_free_ (&swr);
    f.layout_uninit (&stereo);
    if (frame != nullptr) f.frame_free (&frame);
    if (packet != nullptr) f.packet_free (&packet);
    if (failed || pcm.size() < 2) return nullptr;
    pcm.resize (pcm.size() - pcm.size() % 2);
    return WindowsDecoder::fromInterleaved (std::move (pcm), 2, (double) outRate);
}

bool FfmpegDecoder::readTags (const juce::File& file, Tags& tags)
{
    auto& f = api();
    if (! f.ok || ! file.existsAsFile()) return false;
    Input in (f);
    if (! in.open (file, false)) return false;
    if (in.fmt->duration > 0) tags.seconds = (double) in.fmt->duration / AV_TIME_BASE;
    // Containers keep tags on the file (MP4, ASF, APE…) or on the stream (Ogg / Opus).
    auto get = [&] (std::initializer_list<const char*> keys)
    {
        for (auto* dict : { in.fmt->metadata, in.fmt->streams[in.stream]->metadata })
            for (auto* k : keys)
                if (dict != nullptr)
                    if (auto* e = f.dict_get (dict, k, nullptr, 0); e != nullptr && e->value != nullptr && e->value[0] != 0)
                        return juce::String::fromUTF8 (e->value).trim();
        return juce::String();
    };
    tags.title = get ({ "title", "WM/Title" });
    tags.artist = get ({ "artist", "album_artist", "WM/AlbumArtist", "author" });
    tags.album = get ({ "album", "WM/AlbumTitle" });
    tags.genre = get ({ "genre", "WM/Genre" });
    tags.comment = get ({ "comment", "description" });
    tags.key = get ({ "initialkey", "key", "TKEY", "WM/InitialKey" });
    tags.bpm = get ({ "bpm", "TBPM", "WM/BeatsPerMinute", "tempo" }).getDoubleValue();
    return true;
}

const juce::StringArray& FfmpegDecoder::extensions()
{
    static const juce::StringArray e {
        "wma", "asf", "xwma", "opus", "oga", "ogx", "spx", "ape", "wv", "dsf", "dff", "mpc", "mp+", "mpp", "tta",
        "ac3", "eac3", "ec3", "dts", "thd", "mlp", "amr", "awb", "ra", "rm", "tak", "shn", "mka", "webm", "weba",
        "m4b", "m4r", "3gp", "3ga", "au", "snd", "voc", "oma", "at3", "aa3", "gsm", "mp1", "m2a", "mpga", "aifc",
        "w64", "rf64", "caf", "adts", "loas",
        // video files: OpenMix plays their audio (music videos, MPEG, DVD rips…)
        "mpeg", "mpg", "mpe", "m2p", "vob", "ts", "mts", "m2ts", "m4v", "mov", "qt", "avi", "divx", "mkv",
        "flv", "f4v", "wmv", "3g2", "ogv", "mxf", "dv" };
    return e;
}

} // namespace om
