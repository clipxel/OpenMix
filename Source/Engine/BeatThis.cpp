#include "BeatThis.h"
#include "SincResampler.h"
#include "../Library/Library.h"
#include <juce_dsp/juce_dsp.h>
#include <cmath>
#include <mutex>

#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>

namespace om
{
bool sharedOrtReady();                                                           // Stems.cpp
std::unique_ptr<Ort::Session> sharedOrtSession (const juce::File& model, int threads);

namespace BeatThis
{
namespace
{
    constexpr double rate = 22050.0;
    constexpr int fftOrder = 10, nFft = 1 << fftOrder, hop = 441, nMels = 128, nBins = nFft / 2 + 1;
    constexpr double fMin = 30.0, fMax = 11000.0;
    constexpr int chunk = 1500, border = 6;

    // Slaney mel scale (as librosa / torchaudio "slaney").
    double hzToMel (double f)
    {
        constexpr double fSp = 200.0 / 3.0, minLogHz = 1000.0, minLogMel = minLogHz / fSp;
        const double logStep = std::log (6.4) / 27.0;
        return f >= minLogHz ? minLogMel + std::log (f / minLogHz) / logStep : f / fSp;
    }
    double melToHz (double m)
    {
        constexpr double fSp = 200.0 / 3.0, minLogHz = 1000.0, minLogMel = minLogHz / fSp;
        const double logStep = std::log (6.4) / 27.0;
        return m >= minLogMel ? minLogHz * std::exp (logStep * (m - minLogMel)) : fSp * m;
    }

    struct MelBank
    {
        // Triangular filters, no area normalisation; each band keeps its non-zero bin range.
        std::vector<float> w;          // nMels × nBins
        std::vector<int> lo, hi;
        std::vector<float> window;     // periodic Hann

        MelBank() : w ((size_t) nMels * nBins, 0.0f), lo (nMels, 0), hi (nMels, 0), window (nFft)
        {
            std::vector<double> pts (nMels + 2);
            const double m0 = hzToMel (fMin), m1 = hzToMel (fMax);
            for (int i = 0; i < nMels + 2; ++i)
                pts[(size_t) i] = melToHz (m0 + (m1 - m0) * i / (nMels + 1));
            for (int m = 0; m < nMels; ++m)
            {
                const double a = pts[(size_t) m], b = pts[(size_t) m + 1], c = pts[(size_t) m + 2];
                lo[(size_t) m] = nBins; hi[(size_t) m] = 0;
                for (int k = 0; k < nBins; ++k)
                {
                    const double f = rate * 0.5 * k / (nBins - 1);
                    const double v = juce::jmax (0.0, juce::jmin ((f - a) / (b - a), (c - f) / (c - b)));
                    if (v > 0.0)
                    {
                        w[(size_t) m * nBins + (size_t) k] = (float) v;
                        lo[(size_t) m] = juce::jmin (lo[(size_t) m], k);
                        hi[(size_t) m] = juce::jmax (hi[(size_t) m], k + 1);
                    }
                }
            }
            for (int i = 0; i < nFft; ++i)
                window[(size_t) i] = (float) (0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * i / nFft));
        }
    };

    const MelBank& melBank() { static const MelBank b; return b; }

    struct Model
    {
        std::mutex lock;
        bool tried = false;
        std::unique_ptr<Ort::Session> session;
    };
    Model& model() { static auto* m = new Model(); return *m; }   // kept until the process ends

    Ort::Session* session()
    {
        auto& m = model();
        const std::lock_guard<std::mutex> l (m.lock);
        if (! m.tried)
        {
            m.tried = true;
            const auto f = modelFile();
            if (f.existsAsFile() && sharedOrtReady())
            {
                try { m.session = sharedOrtSession (f, 2); }
                catch (const std::exception& e) { DBG ("Beat This: " << e.what()); }
            }
        }
        return m.session.get();
    }
}

juce::File modelFile()
{
    juce::Array<juce::File> c;
    const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
   #if JUCE_MAC
    c.add (juce::File::getSpecialLocation (juce::File::currentApplicationFile).getChildFile ("Contents/Resources").getChildFile (modelName));
   #elif JUCE_LINUX
    c.add (exe.getParentDirectory().getSiblingFile ("share").getChildFile ("openmix").getChildFile (modelName));
   #endif
    c.add (exe.getParentDirectory().getChildFile (modelName));
    c.add (Library::dataFolder().getChildFile ("Analysis").getChildFile (modelName));
    for (const auto& f : c)
        if (f.existsAsFile())
            return f;
    return c.getLast();
}

bool available() { return session() != nullptr; }

std::vector<float> logMel (const float* x, int n, int& frames)
{
    const auto& mb = melBank();
    frames = n / hop + 1;                      // centred frames, reflect padding of nFft / 2
    std::vector<float> out ((size_t) frames * nMels);
    juce::dsp::FFT fft (fftOrder);
    std::vector<float> buf ((size_t) nFft * 2);
    const float norm = 1.0f / std::sqrt ((float) nFft);
    auto at = [&] (int i)
    {
        if (n < 2) return n == 1 ? x[0] : 0.0f;
        while (i < 0 || i >= n) i = i < 0 ? -i : 2 * (n - 1) - i;     // reflect, edge not repeated
        return x[i];
    };
    for (int fr = 0; fr < frames; ++fr)
    {
        const int start = fr * hop - nFft / 2;
        std::fill (buf.begin(), buf.end(), 0.0f);
        for (int i = 0; i < nFft; ++i)
            buf[(size_t) i] = at (start + i) * mb.window[(size_t) i];
        fft.performFrequencyOnlyForwardTransform (buf.data(), true);
        float* row = out.data() + (size_t) fr * nMels;
        for (int m = 0; m < nMels; ++m)
        {
            const float* w = mb.w.data() + (size_t) m * nBins;
            float acc = 0.0f;
            for (int k = mb.lo[(size_t) m]; k < mb.hi[(size_t) m]; ++k)
                acc += w[k] * buf[(size_t) k];
            row[m] = std::log1p (1000.0f * acc * norm);
        }
    }
    return out;
}

bool runNetwork (const std::vector<float>& spect, int frames, std::vector<float>& beat, std::vector<float>& down)
{
    auto* s = session();
    if (s == nullptr || frames <= 0) return false;
    beat.assign ((size_t) frames, -1000.0f);
    down.assign ((size_t) frames, -1000.0f);

    // Chunks of 1500 frames overlapping by the 6-frame border the network was not trained on;
    // the first and last are padded, the last one ends at the end of the track (as the reference).
    std::vector<int> starts;
    for (int st = -border; st < frames - border; st += chunk - 2 * border)
        starts.push_back (st);
    if (frames > chunk - 2 * border)
        starts.back() = frames - (chunk - border);

    try
    {
        auto mem = Ort::MemoryInfo::CreateCpu (OrtArenaAllocator, OrtMemTypeDefault);
        std::vector<float> in;
        // Reverse order: earlier chunks overwrite later ones where they overlap ("keep first").
        for (auto it = starts.rbegin(); it != starts.rend(); ++it)
        {
            const int st = *it;
            const int from = juce::jmax (st, 0), to = juce::jmin (st + chunk, frames);
            const int padL = juce::jmax (0, -st);
            const int padR = juce::jmax (0, juce::jmin (border, st + chunk - frames));
            const int len = padL + (to - from) + padR;
            in.assign ((size_t) len * nMels, 0.0f);
            std::copy (spect.begin() + (long) from * nMels, spect.begin() + (long) to * nMels, in.begin() + (long) padL * nMels);
            const int64_t shape[3] { 1, len, nMels };
            auto x = Ort::Value::CreateTensor<float> (mem, in.data(), in.size(), shape, 3);
            const char* inN[] { "spect" };
            const char* outN[] { "beat", "downbeat" };
            auto y = s->Run (Ort::RunOptions { nullptr }, inN, &x, 1, outN, 2);
            const float* b = y[0].GetTensorData<float>();
            const float* d = y[1].GetTensorData<float>();
            for (int j = border; j < len - border; ++j)
            {
                const int pos = st + j;      // chunk frame j sits at piece frame st + j (padding included)
                if (pos >= 0 && pos < frames)
                {
                    beat[(size_t) pos] = b[j];
                    down[(size_t) pos] = d[j];
                }
            }
        }
    }
    catch (const std::exception& e)
    {
        DBG ("Beat This: " << e.what());
        return false;
    }
    return true;
}

Activations analyse (const juce::AudioBuffer<float>& audio, double sr, const std::atomic<bool>* abortFlag)
{
    Activations act;
    const int n = audio.getNumSamples(), chans = audio.getNumChannels();
    if (sr <= 0.0 || n <= 0 || chans <= 0 || session() == nullptr)
        return act;

    std::vector<float> mono ((size_t) n);
    for (int ch = 0; ch < chans; ++ch)
    {
        const float* src = audio.getReadPointer (ch);
        for (int i = 0; i < n; ++i) mono[(size_t) i] += src[i];
    }
    for (auto& v : mono) v /= (float) chans;

    const double k = sr / rate;
    const int n22 = (int) std::floor (n / k);
    std::vector<float> x ((size_t) n22);
    const auto& sinc = SincResampler::get();
    for (int i = 0; i < n22; ++i)
        x[(size_t) i] = sinc.interpolate (mono.data(), n, i * k, k);
    mono = {};
    if (abortFlag != nullptr && abortFlag->load()) return act;

    int frames = 0;
    const auto spect = logMel (x.data(), n22, frames);
    if (abortFlag != nullptr && abortFlag->load()) return act;

    std::vector<float> b, d;
    if (! runNetwork (spect, frames, b, d))
        return act;
    auto sigmoid = [] (float v) { return 1.0f / (1.0f + std::exp (-v)); };
    act.beat.resize (b.size());
    act.downbeat.resize (d.size());
    for (size_t i = 0; i < b.size(); ++i) { act.beat[i] = sigmoid (b[i]); act.downbeat[i] = sigmoid (d[i]); }
    return act;
}

} // namespace BeatThis
} // namespace om
