#include "WindowsDecoder.h"

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <mfapi.h>
 #include <mfidl.h>
 #include <mfreadwrite.h>
 #include <mferror.h>
 #pragma comment (lib, "mfplat.lib")
 #pragma comment (lib, "mfreadwrite.lib")
 #pragma comment (lib, "mfuuid.lib")
 #pragma comment (lib, "ole32.lib")
#endif

namespace om
{

namespace
{
    class MemoryReader final : public juce::AudioFormatReader
    {
    public:
        MemoryReader (std::vector<float> data, int channels, double rate)
            : juce::AudioFormatReader (nullptr, "Media Foundation"), pcm (std::move (data))
        {
            numChannels = (unsigned int) channels;
            sampleRate = rate;
            bitsPerSample = 32;
            usesFloatingPointData = true;
            lengthInSamples = (juce::int64) (pcm.size() / (size_t) channels);
        }

        bool readSamples (int* const* dest, int numDest, int offset, juce::int64 start, int num) override
        {
            const int ch = (int) numChannels;
            for (int c = 0; c < numDest; ++c)
            {
                if (dest[c] == nullptr) continue;
                auto* out = reinterpret_cast<float*> (dest[c]) + offset;
                const int src = juce::jmin (c, ch - 1);
                for (int i = 0; i < num; ++i)
                {
                    const auto s = start + i;
                    out[i] = s >= 0 && s < lengthInSamples ? pcm[(size_t) (s * ch + src)] : 0.0f;
                }
            }
            return true;
        }

    private:
        std::vector<float> pcm;
    };

   #if JUCE_WINDOWS
    template <typename T> struct Com
    {
        T* p = nullptr;
        ~Com() { if (p != nullptr) p->Release(); }
        T** operator&() { return &p; }
        T* operator->() const { return p; }
    };
   #endif
}

std::unique_ptr<juce::AudioFormatReader> WindowsDecoder::fromInterleaved (std::vector<float> pcm, int channels, double sampleRate)
{
    if (channels <= 0 || sampleRate <= 0.0 || pcm.size() < (size_t) channels) return nullptr;
    return std::make_unique<MemoryReader> (std::move (pcm), channels, sampleRate);
}

std::unique_ptr<juce::AudioFormatReader> WindowsDecoder::open (const juce::File& file)
{
   #if JUCE_WINDOWS
    if (! file.existsAsFile()) return nullptr;

    // Media Foundation needs COM on this thread (loader threads may not have it).
    const HRESULT com = CoInitializeEx (nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED (com);
    struct Cleanup { bool com; ~Cleanup() { MFShutdown(); if (com) CoUninitialize(); } };
    if (FAILED (MFStartup (MF_VERSION, MFSTARTUP_LITE)))
    {
        if (uninit) CoUninitialize();
        return nullptr;
    }
    Cleanup cleanup { uninit };

    std::vector<float> pcm;
    int channels = 0;
    double rate = 0.0;
    {
        Com<IMFSourceReader> reader;
        if (FAILED (MFCreateSourceReaderFromURL (file.getFullPathName().toWideCharPointer(), nullptr, &reader)))
            return nullptr;
        const DWORD audio = (DWORD) MF_SOURCE_READER_FIRST_AUDIO_STREAM;
        reader->SetStreamSelection ((DWORD) MF_SOURCE_READER_ALL_STREAMS, FALSE);
        if (FAILED (reader->SetStreamSelection (audio, TRUE)))
            return nullptr;

        {
            Com<IMFMediaType> want;
            if (FAILED (MFCreateMediaType (&want))) return nullptr;
            want->SetGUID (MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            want->SetGUID (MF_MT_SUBTYPE, MFAudioFormat_Float);
            if (FAILED (reader->SetCurrentMediaType (audio, nullptr, want.p))) return nullptr;
        }
        {
            Com<IMFMediaType> got;
            if (FAILED (reader->GetCurrentMediaType (audio, &got))) return nullptr;
            UINT32 c = 0, sr = 0;
            got->GetUINT32 (MF_MT_AUDIO_NUM_CHANNELS, &c);
            got->GetUINT32 (MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
            channels = (int) c;
            rate = (double) sr;
        }
        if (channels <= 0 || channels > 8 || rate <= 0.0) return nullptr;

        // Room for the whole song at once (no growing copies while decoding).
        PROPVARIANT duration;
        PropVariantInit (&duration);
        if (SUCCEEDED (reader->GetPresentationAttribute ((DWORD) MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &duration))
            && duration.vt == VT_UI8)
        {
            const double seconds = (double) duration.uhVal.QuadPart / 1.0e7;
            if (seconds > 0.0 && seconds < 4.0 * 3600.0)
                pcm.reserve ((size_t) (seconds * rate * channels) + 65536);
        }
        PropVariantClear (&duration);

        for (;;)
        {
            DWORD flags = 0;
            Com<IMFSample> sample;
            if (FAILED (reader->ReadSample (audio, 0, nullptr, &flags, nullptr, &sample))) break;
            if (sample.p != nullptr)
            {
                Com<IMFMediaBuffer> buffer;
                if (SUCCEEDED (sample->ConvertToContiguousBuffer (&buffer)))
                {
                    BYTE* data = nullptr;
                    DWORD bytes = 0;
                    if (SUCCEEDED (buffer->Lock (&data, nullptr, &bytes)))
                    {
                        const auto* f = reinterpret_cast<const float*> (data);
                        pcm.insert (pcm.end(), f, f + bytes / sizeof (float));
                        buffer->Unlock();
                    }
                }
            }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0 || (flags & MF_SOURCE_READERF_ERROR) != 0) break;
        }
    }
    pcm.resize (pcm.size() - pcm.size() % (size_t) channels);
    return fromInterleaved (std::move (pcm), channels, rate);
   #else
    juce::ignoreUnused (file);
    return nullptr;
   #endif
}

} // namespace om
