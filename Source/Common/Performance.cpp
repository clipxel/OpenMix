#include "Performance.h"
#include "Strings.h"
#include "../Engine/TrackAnalysis.h"
#include "../Engine/BeatThis.h"

namespace om::Performance
{
namespace
{
    std::atomic<int> profile { (int) Profile::full };
    thread_local bool measuringClassic = false;     // the scan times the classic grid on its own

    /** 30 s at 11 kHz that sounds like a 4/4 track: a kick every beat at 124 BPM, hats and noise. */
    juce::AudioBuffer<float> testAudio (double rate, double seconds)
    {
        juce::AudioBuffer<float> b (1, (int) (rate * seconds));
        juce::Random rnd (7);
        const double beat = 60.0 / 124.0;
        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            const double t = i / rate;
            const double inBeat = std::fmod (t, beat), inHalf = std::fmod (t + beat * 0.5, beat);
            const double kick = std::exp (-inBeat * 18.0) * std::sin (2.0 * juce::MathConstants<double>::pi * (55.0 + 90.0 * std::exp (-inBeat * 40.0)) * t);
            const double hat = std::exp (-inHalf * 80.0) * (rnd.nextFloat() * 2.0 - 1.0) * 0.3;
            b.setSample (0, i, (float) (0.8 * kick + hat + (rnd.nextFloat() * 2.0 - 1.0) * 0.02));
        }
        return b;
    }

    double timeIt (const std::function<void()>& f)
    {
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        f();
        return (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0;
    }
}

Profile current() noexcept         { return (Profile) profile.load(); }
void setCurrent (Profile p) noexcept { profile = (int) p; }

const char* name (Profile p) noexcept
{
    return p == Profile::full ? "COMPLETO" : p == Profile::normal ? "NORMAL" : "LIVIANO";
}

juce::String explain (Profile p)
{
    switch (p)
    {
        case Profile::full:
            return juce::String::fromUTF8 ("Todo encendido: grilla con inteligencia artificial y cambios de tempo, stems al cargar cada tema y pantalla a 60 cuadros.");
        case Profile::normal:
            return juce::String::fromUTF8 ("Grilla con inteligencia artificial y cambios de tempo, stems en modo RÁPIDO al cargar y la biblioteca se analiza de a un tema, para no frenar la computadora.");
        case Profile::light:
        default:
            return juce::String::fromUTF8 ("Para computadoras de pocos recursos: grilla clásica (BPM fijo, mucho más rápida de analizar), stems solo si los pedís con el botón STEMS, biblioteca de a un tema y pantalla a 30 cuadros.");
    }
}

bool neuralGrid() noexcept   { return ! measuringClassic && current() != Profile::light; }
int analysisJobs() noexcept  { return current() == Profile::full ? 2 : 1; }
int frameRate() noexcept     { return current() == Profile::light ? 30 : 60; }

juce::String Scan::summary() const
{
    juce::String s = cpu.isNotEmpty() ? cpu : "Procesador desconocido"_u;
    s << " · "_u << threads << (threads == 1 ? " núcleo"_u : " núcleos"_u) << " · "_u << ramGb << " GB de RAM · analiza un tema en "_u
      << (secondsPerTrack < 10 ? juce::String (juce::jmax (0.1, secondsPerTrack), 1) : juce::String (juce::roundToInt (secondsPerTrack))) << " s";
    return s;
}

Scan scan()
{
    Scan s;
    s.cpu = juce::SystemStats::getCpuModel().trim();
    if (s.cpu.isEmpty()) s.cpu = juce::SystemStats::getCpuVendor().trim();
    s.cores = juce::SystemStats::getNumPhysicalCpus();
    s.threads = juce::SystemStats::getNumCpus();
    s.ramGb = (int) std::round (juce::SystemStats::getMemorySizeInMegabytes() / 1024.0);
   #if JUCE_INTEL
    s.avx2 = juce::SystemStats::hasAVX2();
   #endif
    s.neuralAvailable = BeatThis::available();

    const double rate = 11025.0, seconds = 30.0;
    const auto audio = testAudio (rate, seconds);

    // Classic grid (what every profile runs).
    measuringClassic = true;
    double classic = 1.0e9;
    for (int i = 0; i < 2; ++i)      // the best of two: a busy moment should not pick a lighter profile
        classic = juce::jmin (classic, timeIt ([&] { juce::ignoreUnused (Analysis::detectBeatGrid (audio, rate)); }));
    measuringClassic = false;

    // The neural network (the heavy part of the full analysis), after loading it once.
    double neural = 0.0;
    if (s.neuralAvailable)
    {
        juce::AudioBuffer<float> warm (1, (int) (rate * 2.0));
        warm.copyFrom (0, 0, audio, 0, 0, warm.getNumSamples());
        juce::ignoreUnused (BeatThis::analyse (warm, rate));
        neural = 1.0e9;
        for (int i = 0; i < 2; ++i)
            neural = juce::jmin (neural, timeIt ([&] { juce::ignoreUnused (BeatThis::analyse (audio, rate)); }));
    }

    // A 3.5-minute track is 7 times the test, plus about 10 % for decoding.
    const double scale = 210.0 / seconds * 1.1;
    // The classic grid has a fixed part that does not grow with the length (measured on real tracks:
    // a 3.5-minute track takes about half of what 30 s of this test takes ×7; the same for the network).
    const double withNeural = (classic + neural) * scale * 0.5;
    if (juce::SystemStats::getEnvironmentVariable ("OPENMIX_SCAN_DEBUG", {}).isNotEmpty())
        std::fprintf (stderr, "classic30 %.3f  neural30 %.3f\n", classic, neural);
    s.secondsPerTrack = withNeural;

    if (s.ramGb < 6 || s.threads < 4 || withNeural > 25.0)
        s.suggested = Profile::light;
    else if (s.ramGb >= 16 && s.threads >= 8 && withNeural <= 6.0)
        s.suggested = Profile::full;
    else
        s.suggested = Profile::normal;

    if (s.suggested == Profile::light)
        s.secondsPerTrack = classic * scale * 0.5;          // what it will actually take with the light profile
    return s;
}

} // namespace om::Performance
