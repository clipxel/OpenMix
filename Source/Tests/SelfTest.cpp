#include "SelfTest.h"
#include "../Engine/AudioEngine.h"
#include "../Engine/BeatThis.h"
#include "../Engine/WindowsDecoder.h"
#include "../Engine/FfmpegDecoder.h"
#include "../Engine/VideoMixer.h"
#include "../Control/Actions.h"
#include "../Control/MidiEngine.h"
#include "../Control/ControllerLibrary.h"
#include "../Control/ControllerScreens.h"
#include "../Control/MappingWizard.h"
#include "../Control/MappingImport.h"
#include "../Control/AutoMix.h"
#include "../Control/MapAssistant.h"
#include "../Library/GoogleDrive.h"
#include "../Library/DriveSearch.h"
#include "../Common/Updater.h"
#include <juce_cryptography/juce_cryptography.h>
#include <set>
#include "../Library/Library.h"
#include "../Library/UsbExport.h"
#include "../Library/VolumeCueStore.h"
#include "../Engine/SincResampler.h"
#include "../Engine/MasterLimiter.h"
#include "../Engine/FxUnit.h"
#include "../Engine/BeatFx.h"
#include "../Engine/ChannelStrip.h"
#include "../Common/Strings.h"
#include "../UI/Views/DeckView.h"
#include "../UI/DockLayout.h"
#include "../UI/Views/LibraryView.h"
#include "../Library/DeviceMonitor.h"

namespace om
{

namespace
{
    struct Report
    {
        int passed = 0, failed = 0;
        void check (bool ok, const juce::String& what, const juce::String& detail = {})
        {
            (ok ? passed : failed)++;
            std::cout << (ok ? "  PASS  " : "  FAIL  ") << (what + (detail.isNotEmpty() ? "  (" + detail + ")" : juce::String())).toRawUTF8() << std::endl;
        }
    };

    constexpr double sr = 48000.0;
    constexpr int block = 512;

    /** Renders the deck for `seconds` of output time. */
    void run (Deck& d, double seconds)
    {
        std::vector<float> l (block), r (block);
        const int blocks = (int) std::ceil (seconds * sr / block);
        for (int i = 0; i < blocks; ++i)
            d.render (l.data(), r.data(), block);
    }

    LoadedTrackPtr decode (AudioEngine& engine, const juce::File& f)
    {
        std::unique_ptr<juce::AudioFormatReader> reader (engine.getFormatManager().createReaderFor (f));
        if (reader == nullptr) return nullptr;
        auto t = std::make_shared<LoadedTrack>();
        t->file = f;
        t->sampleRate = reader->sampleRate;
        t->audio.setSize (2, (int) reader->lengthInSamples);
        reader->read (&t->audio, 0, (int) reader->lengthInSamples, 0, true, true);
        t->setGrid (Analysis::detectBeatGrid (t->audio, t->sampleRate));
        return t;
    }
}

namespace
{
    /** Residual (THD+N) of a captured sine relative to its best-fit pure sine, in dB. */
    double sineResidualDb (const std::vector<float>& y, double freq, double fs, int skip)
    {
        // Full least-squares fit of a·sin + b·cos + c (valid for any window length).
        double Sss = 0, Scc = 0, Ssc = 0, Ss = 0, Sc = 0, N = 0, Sys = 0, Syc = 0, Sy = 0;
        for (size_t i = (size_t) skip; i < y.size(); ++i)
        {
            const double ph = juce::MathConstants<double>::twoPi * freq * (double) i / fs;
            const double sn = std::sin (ph), cs = std::cos (ph);
            Sss += sn * sn; Scc += cs * cs; Ssc += sn * cs; Ss += sn; Sc += cs; N += 1;
            Sys += y[i] * sn; Syc += y[i] * cs; Sy += y[i];
        }
        // Solve the 3×3 normal equations (Cramer).
        const double m[3][3] = { { Sss, Ssc, Ss }, { Ssc, Scc, Sc }, { Ss, Sc, N } };
        const double v[3] = { Sys, Syc, Sy };
        auto det3 = [] (const double a3[3][3])
        {
            return a3[0][0] * (a3[1][1] * a3[2][2] - a3[1][2] * a3[2][1]) - a3[0][1] * (a3[1][0] * a3[2][2] - a3[1][2] * a3[2][0])
                 + a3[0][2] * (a3[1][0] * a3[2][1] - a3[1][1] * a3[2][0]);
        };
        const double d = det3 (m);
        double coef[3];
        for (int k = 0; k < 3; ++k)
        {
            double mk[3][3];
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) mk[r][c] = c == k ? v[r] : m[r][c];
            coef[k] = det3 (mk) / d;
        }
        double sig = 0, err = 0;
        for (size_t i = (size_t) skip; i < y.size(); ++i)
        {
            const double ph = juce::MathConstants<double>::twoPi * freq * (double) i / fs;
            const double model = coef[0] * std::sin (ph) + coef[1] * std::cos (ph);
            sig += model * model;
            const double e = y[i] - model - coef[2];
            err += e * e;
        }
        return 10.0 * std::log10 (juce::jmax (1e-30, err) / juce::jmax (1e-30, sig));
    }

    std::shared_ptr<LoadedTrack> sineTrack (double freq, double fs, double seconds, float amp)
    {
        auto t = std::make_shared<LoadedTrack>();
        t->sampleRate = fs;
        const int n = (int) (fs * seconds);
        t->audio.setSize (2, n);
        for (int i = 0; i < n; ++i)
        {
            const float v = amp * (float) std::sin (juce::MathConstants<double>::twoPi * freq * i / fs);
            t->audio.setSample (0, i, v);
            t->audio.setSample (1, i, v);
        }
        return t;
    }

    std::vector<float> capture (Deck& d, double seconds)
    {
        std::vector<float> out, l (block), r (block);
        const int blocks = (int) (seconds * sr / block);
        for (int b = 0; b < blocks; ++b)
        {
            d.render (l.data(), r.data(), block);
            out.insert (out.end(), l.begin(), l.end());
        }
        return out;
    }

    float hermiteRef (const float* d, int n, double p)
    {
        const int i = (int) p;
        const float t = (float) (p - (double) i);
        auto s = [d, n] (int k) { return d[juce::jlimit (0, n - 1, k)]; };
        const float y0 = s (i - 1), y1 = s (i), y2 = s (i + 1), y3 = s (i + 2);
        const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * t + c2) * t + c1) * t + y1;
    }
}

static void audioQualityTests (Report& rep)
{
    std::cout << "== Calidad de audio" << std::endl;

    // Resampling 44.1 kHz → 48 kHz, 10 kHz tone: sinc vs. the previous Hermite interpolation.
    {
        auto t = sineTrack (10000.0, 44100.0, 4.0, 0.5f);
        Deck d (0);
        d.prepare (sr);
        d.setTrack (t);
        d.setKeyLock (false);
        d.setPlaying (true);
        const auto y = capture (d, 1.0);
        const double sincDb = sineResidualDb (y, 10000.0, sr, 4800);

        std::vector<float> h;
        const float* src = t->audio.getReadPointer (0);
        double pos = 0.0;
        for (size_t i = 0; i < y.size(); ++i, pos += 44100.0 / sr)
            h.push_back (hermiteRef (src, t->audio.getNumSamples(), pos) * 1.0f);
        const double hermDb = sineResidualDb (h, 10000.0, sr, 4800);

        rep.check (sincDb < -85.0, "Remuestreo 44.1→48 kHz, tono 10 kHz: THD+N "_u + juce::String (sincDb, 1) + " dB",
                   "antes (Hermite): " + juce::String (hermDb, 1) + " dB");
    }

    // Key lock with the pitch moved: same pitch, and a loud clipped master keeps its peaks
    // (the phase vocoder raised them several dB and the limiter squashed the track).
    {
        auto tone = sineTrack (1000.0, 48000.0, 4.0, 0.5f);
        Deck d (0);
        d.prepare (sr);
        d.setTrack (tone);
        d.setKeyLock (true);
        d.setPitch (0.03);
        d.setPlaying (true);
        const auto y = capture (d, 1.5);
        const std::vector<float> tail (y.begin() + (long) (y.size() / 3), y.end());
        const double db = sineResidualDb (tail, 1000.0, sr, 4800);
        rep.check (db < -40.0, "Key lock +3 %, tono 1 kHz: sigue en 1 kHz, THD+N "_u + juce::String (db, 1) + " dB");

        // Pitch fader all the way down (range ±100 %) with key lock and back: the deck stops at 0
        // and plays again when the fader returns (the stretcher used to run ahead and go silent).
        {
            Deck z (0);
            z.prepare (sr);
            z.setTrack (tone);
            z.setKeyLock (true);
            z.setPitchRange (1.0);
            z.setPlaying (true);
            capture (z, 0.5);
            for (int k = 1; k <= 20; ++k) { z.setPitch (-0.05 * k); capture (z, 0.05); }
            capture (z, 0.3);
            const double p0 = z.getPosition();
            capture (z, 0.5);
            const double moved = std::abs (z.getPosition() - p0) * 1000.0;
            for (int k = 19; k >= 0; --k) { z.setPitch (-0.05 * k); capture (z, 0.05); }
            const auto back = capture (z, 0.6);
            double e = 0.0;
            for (size_t i = back.size() / 2; i < back.size(); ++i) e += (double) back[i] * back[i];
            const double rms = std::sqrt (e / (double) (back.size() / 2));
            rep.check (moved < 1.0 && rms > 0.3, "Key lock con el pitch a −100 %: se detiene y vuelve a sonar",
                       "se movió " + juce::String (moved, 2) + " ms, nivel al volver " + juce::String (rms, 3));
        }

        auto loud = sineTrack (60.0, 48000.0, 6.0, 1.0f);
        juce::Random rnd (11);
        float inPeak = 0.0f;
        for (int i = 0; i < loud->audio.getNumSamples(); ++i)
        {
            const double tt = i / 48000.0, beat = std::fmod (tt, 0.5);
            const double kick = std::exp (-beat * 18.0) * std::sin (juce::MathConstants<double>::twoPi * (50.0 + 90.0 * std::exp (-beat * 30.0)) * beat);
            const double v = 1.8 * kick + 0.7 * std::sin (juce::MathConstants<double>::twoPi * 110.0 * tt)
                           + 0.35 * std::sin (juce::MathConstants<double>::twoPi * 2300.0 * tt) + 0.25 * (rnd.nextFloat() * 2.0f - 1.0f);
            const float x = (float) std::tanh (1.6 * v) * 0.99f;               // a loud, clipped master
            loud->audio.setSample (0, i, x);
            loud->audio.setSample (1, i, x);
            inPeak = juce::jmax (inPeak, std::abs (x));
        }
        for (const double p : { 0.03, -0.04 })
        {
            Deck dl (0);
            dl.prepare (sr);
            dl.setTrack (loud);
            dl.setKeyLock (true);
            dl.setPitch (p);
            dl.setPlaying (true);
            const auto out = capture (dl, 4.0);
            float outPeak = 0.0f;
            for (auto v : out) outPeak = juce::jmax (outPeak, std::abs (v));
            const double rise = juce::Decibels::gainToDecibels (outPeak / inPeak);
            rep.check (rise < 0.5, "Key lock con pitch "_u + (p > 0 ? "+" : "") + juce::String (p * 100.0, 0)
                                   + " % no sube los picos de un master fuerte", juce::String (rise, 2) + " dB");
        }
    }

    // Pitch +8 % on a 1 kHz tone.
    {
        auto t = sineTrack (1000.0, 48000.0, 4.0, 0.5f);
        Deck d (0);
        d.prepare (sr);
        d.setTrack (t);
        d.setKeyLock (false);                 // this measures the resampler (pitch follows speed)
        d.setPitch (0.08);
        d.setPlaying (true);
        const auto y = capture (d, 1.0);
        const double db = sineResidualDb (y, 1080.0, sr, 4800);
        rep.check (db < -90.0, "Pitch +8 %, tono 1 kHz: THD+N "_u + juce::String (db, 1) + " dB");

        Deck d2 (0);
        d2.prepare (sr);
        d2.setTrack (t);
        d2.setKeyLock (false);
        d2.setPitchRange (0.5);
        d2.setPitch (0.3);
        d2.setPlaying (true);
        const double db30 = sineResidualDb (capture (d2, 1.0), 1300.0, sr, 4800);
        rep.check (db30 < -90.0, "Pitch +30 %, tono 1 kHz: THD+N "_u + juce::String (db30, 1) + " dB");
    }

    // Clicks: loops whose length is not a whole number of periods, hot-cue jumps while playing.
    {
        auto clickScore = [] (const std::vector<float>& y)
        {
            // Largest second difference relative to what a clean 1 kHz tone produces.
            float worst = 0.0f;
            for (size_t i = 4800; i + 1 < y.size(); ++i)
                worst = juce::jmax (worst, std::abs (y[i + 1] - 2.0f * y[i] + y[i - 1]));
            const float clean = 0.5f * (float) std::pow (juce::MathConstants<double>::twoPi * 1000.0 / sr, 2.0);
            return worst / clean;   // 1.0 = as smooth as the tone itself
        };

        auto t = sineTrack (1000.0, 48000.0, 10.0, 0.5f);
        t->setGrid (BeatGrid { 123.0, 0.0 });      // loop lengths deliberately not period-aligned
        for (bool kl : { false, true })
        {
            const juce::String tag = kl ? " con key lock" : " sin key lock";
            Deck d (0);
            d.prepare (sr);
            d.setTrack (t);
            d.setKeyLock (kl);
            d.setPlaying (true);
            run (d, 0.3);
            const double base = clickScore (capture (d, 0.5));     // the path's own smoothness (stretcher adds a little)
            d.setAutoLoop (0.25);
            const auto loopCap = capture (d, 1.0);
            const double loopScore = clickScore (loopCap);
            d.exitLoop();
            rep.check (loopScore < juce::jmax (3.0, base * 1.5), "Loop sin clics al volver al inicio"_u + tag,
                       "salto x" + juce::String (loopScore, 1) + " (base x" + juce::String (base, 1) + ")");

            std::vector<float> y, l (block), r (block);
            for (int b = 0; b < 200; ++b)
            {
                if (b % 20 == 10) d.seek (1.0 + b * 0.0137);        // jump while playing
                d.render (l.data(), r.data(), block);
                y.insert (y.end(), l.begin(), l.end());
            }
            const double jumpScore = clickScore (y);
            rep.check (jumpScore < juce::jmax (3.0, base * 1.5), "Saltos de hot cue sin clics"_u + tag,
                       "salto x" + juce::String (jumpScore, 1) + " (base x" + juce::String (base, 1) + ")");
        }
    }

    // Every effect: stable output (no NaN / runaway) on a full-scale tone, on and off.
    {
        bool allOk = true;
        juce::String bad;
        for (int t = 0; t < (int) FxUnit::Type::numTypes; ++t)
        {
            const auto type = (FxUnit::Type) t;
            if (type == FxUnit::Type::plugin) continue;
            FxUnit fx;
            fx.prepare (sr, block);
            fx.type = t;
            fx.wet = 1.0f;
            fx.param = 0.7f;
            std::vector<float> l (block), r (block);
            float peak = 0.0f;
            bool finite = true;
            double ph = 0.0;
            for (int b = 0; b < 200; ++b)
            {
                fx.enabled = b < 150;
                for (int i = 0; i < block; ++i, ph += 220.0 / sr) l[(size_t) i] = r[(size_t) i] = 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * ph);
                fx.process (l.data(), r.data(), block, 124.0);
                for (int i = 0; i < block; ++i)
                {
                    finite = finite && std::isfinite (l[(size_t) i]) && std::isfinite (r[(size_t) i]);
                    peak = juce::jmax (peak, std::abs (l[(size_t) i]), std::abs (r[(size_t) i]));
                }
            }
            if (! finite || peak > 4.0f) { allOk = false; bad << FxUnit::typeName (type) << " "; }
        }
        rep.check (allOk, "Motor interno (Color FX): procesa estable (sin NaN ni desbordes)", bad);
    }

    // Functional checks on a few effects.
    {
        auto goertzel = [] (const std::vector<float>& y, double f, size_t from)
        {
            const double w = juce::MathConstants<double>::twoPi * f / sr, c = 2.0 * std::cos (w);
            double s1 = 0, s2 = 0;
            for (size_t i = from; i < y.size(); ++i) { const double s0 = y[i] + c * s1 - s2; s2 = s1; s1 = s0; }
            return s1 * s1 + s2 * s2 - c * s1 * s2;
        };
        auto runFx = [] (FxUnit& fx, double seconds, float inAmp, std::function<void (int)> perBlock = {})
        {
            std::vector<float> out, l (block), r (block);
            double ph = 0.0;
            for (int b = 0; b < (int) (seconds * sr / block); ++b)
            {
                if (perBlock) perBlock (b);
                for (int i = 0; i < block; ++i, ph += 440.0 / sr)
                    l[(size_t) i] = r[(size_t) i] = inAmp * (float) std::sin (juce::MathConstants<double>::twoPi * ph);
                fx.process (l.data(), r.data(), block, 124.0);
                out.insert (out.end(), l.begin(), l.end());
            }
            return out;
        };
        {
            FxUnit fx; fx.prepare (sr, block);
            fx.type = (int) FxUnit::Type::pitch; fx.param = 1.0f; fx.wet = 1.0f; fx.enabled = true;   // +12 st
            const auto y = runFx (fx, 1.0, 0.5f);
            const double ratio = goertzel (y, 880.0, 9600) / juce::jmax (1e-12, goertzel (y, 440.0, 9600));
            rep.check (ratio > 20.0, "Motor interno: pitch +12 sube una octava (440 → 880 Hz)"_u, "relación de energía "_u + juce::String (ratio, 0) + "×"_u);
        }
        for (bool mute : { true, false })
        {
            FxUnit fx; fx.prepare (sr, block);
            fx.type = (int) (mute ? FxUnit::Type::releaseMute : FxUnit::Type::releaseDry);
            fx.wet = 1.0f; fx.enabled = true;
            // 440 Hz is captured into the echo; then the track switches to 880 Hz, so the
            // track and the echo tail can be told apart.
            const double beat = 60.0 / 124.0;
            std::vector<float> y, l (block), r (block);
            double ph = 0.0;
            for (int b = 0; b < (int) (5.0 * sr / block); ++b)
            {
                for (int i = 0; i < block; ++i)
                {
                    const double tSec = ((double) b * block + i) / sr;
                    ph += (tSec < 0.75 * beat ? 440.0 : 880.0) / sr;
                    l[(size_t) i] = r[(size_t) i] = 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * ph);
                }
                fx.process (l.data(), r.data(), block, 124.0);
                y.insert (y.end(), l.begin(), l.end());
            }
            std::vector<float> mid (y.begin() + (long) (1.5 * beat * sr), y.begin() + (long) (3.0 * beat * sr));
            std::vector<float> end (y.end() - (long) (0.5 * sr), y.end());
            const double trackDuring = goertzel (mid, 880.0, 0) / juce::jmax (1e-12, goertzel (end, 880.0, 0) * (double) mid.size() / (double) end.size());
            if (mute) rep.check (trackDuring < 0.01 && ! fx.enabled.load(), "Motor interno (release mute): silencia el tema 4 beats y vuelve solo",
                                 "tema durante el mute: " + juce::String (trackDuring * 100.0, 2) + " %");
            else      rep.check (trackDuring > 0.5 && ! fx.enabled.load(), "Motor interno: release echo DRY deja sonar el tema y vuelve solo"_u,
                                 juce::String (trackDuring * 100.0, 0) + " % del tema");
        }
    }

    // Levels, club mixer style: additive effects (delay/echo/reverb family) never lower the dry track and
    // are clearly audible at full LEVEL/DEPTH, nothing pushes far above the track (≤ +6 dB), and every
    // tail dies away once the input stops.
    {
        juce::String loud, quiet, runaway;
        for (int t = 0; t < (int) FxUnit::Type::numTypes; ++t)
        {
            const auto type = (FxUnit::Type) t;
            if (type == FxUnit::Type::plugin) continue;
            FxUnit fx;
            fx.prepare (sr, block);
            fx.type = t; fx.wet = 1.0f; fx.param = 0.5f; fx.enabled = true;
            juce::Random rnd (42);
            std::vector<float> l (block), r (block);
            double inSq = 0, outSq = 0, diffSq = 0, ph1 = 0, ph2 = 0;
            std::vector<float> dry (block);
            float inPeak = 0, outPeak = 0, tailRms = 0;
            const int total = (int) (8.0 * sr / block), stopAt = (int) (5.0 * sr / block);
            for (int b = 0; b < total; ++b)
            {
                if (b == stopAt && type != FxUnit::Type::releaseDry && type != FxUnit::Type::releaseMute) fx.enabled = false;
                double tail = 0;
                for (int i = 0; i < block; ++i, ph1 += 110.0 / sr, ph2 += 1760.0 / sr)
                {
                    const float x = b < stopAt ? (float) (0.25 * std::sin (juce::MathConstants<double>::twoPi * ph1)
                                                          + 0.12 * std::sin (juce::MathConstants<double>::twoPi * ph2)
                                                          + 0.05 * (rnd.nextFloat() * 2.0f - 1.0f)) : 0.0f;
                    l[(size_t) i] = r[(size_t) i] = dry[(size_t) i] = x;
                    if (b < stopAt) { inSq += (double) x * x; inPeak = juce::jmax (inPeak, std::abs (x)); }
                }
                fx.process (l.data(), r.data(), block, 124.0);
                for (int i = 0; i < block; ++i)
                {
                    if (b < stopAt)
                    {
                        outSq += (double) l[(size_t) i] * l[(size_t) i]; outPeak = juce::jmax (outPeak, std::abs (l[(size_t) i]));
                        const double d = (double) l[(size_t) i] - dry[(size_t) i];
                        if (b > stopAt / 2) diffSq += d * d;
                    }
                    else tail += (double) l[(size_t) i] * l[(size_t) i];
                }
                if (b == total - 1) tailRms = (float) std::sqrt (tail / block);
            }
            const double gainDb = 10.0 * std::log10 (juce::jmax (1e-12, outSq) / juce::jmax (1e-12, inSq));
            using T = FxUnit::Type;
            const bool additive = type == T::delay || type == T::echo || type == T::pingPong || type == T::spiral
                               || type == T::reverb || type == T::tapeEcho
                               || type == T::shimmer || type == T::echoVerb;
            if (gainDb > 6.0 || outPeak > inPeak * 2.5f)
                loud << FxUnit::typeName (type) << " (" << juce::String (gainDb, 1) << " dB) ";
            if (additive)
            {
                const double effDb = 10.0 * std::log10 (juce::jmax (1e-12, diffSq) / juce::jmax (1e-12, inSq * 0.5));
                if (gainDb < -0.5 || effDb < -10.0)
                    quiet << FxUnit::typeName (type) << " (" << juce::String (gainDb, 1) << " / " << juce::String (effDb, 1) << " dB) ";
            }
            if (tailRms > 0.01f)
                runaway << FxUnit::typeName (type) << " ";
        }
        rep.check (loud.isEmpty(), "Motor interno: nada sube más de 6 dB"_u, loud);
        rep.check (quiet.isEmpty(), "Motor interno: delay/echo/reverb no bajan el track"_u, quiet);
        rep.check (runaway.isEmpty(), "Motor interno: las colas se apagan solas"_u, runaway);
    }

    // Vinyl brake as an audio effect: sound stops while on, comes back when off — the deck never stops.
    {
        FxUnit fx;
        fx.prepare (sr, block);
        fx.type = (int) FxUnit::Type::brake; fx.wet = 1.0f; fx.param = 0.0f;   // 0.3 s
        std::vector<float> l (block), r (block);
        double ph = 0;
        auto blockRms = [&] (bool on)
        {
            fx.enabled = on;
            double a = 0;
            for (int i = 0; i < block; ++i, ph += 440.0 / sr) l[(size_t) i] = r[(size_t) i] = 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * ph);
            fx.process (l.data(), r.data(), block, 124.0);
            for (int i = 0; i < block; ++i) a += (double) l[(size_t) i] * l[(size_t) i];
            return std::sqrt (a / block);
        };
        for (int b = 0; b < 40; ++b) blockRms (false);
        double stopped = 0, back = 0;
        for (int b = 0; b < 60; ++b) stopped = blockRms (true);      // 0.64 s on (> 0.3 s brake)
        for (int b = 0; b < 20; ++b) back = blockRms (false);
        rep.check (stopped < 0.01 && back > 0.3, "Motor interno (BRAKE): frena el sonido y vuelve el tema",
                   "en freno " + juce::String (stopped, 3) + ", después "_u + juce::String (back, 3));
    }

    // Sound Color FX: neutral at centre (bit-identical to plain FILTER), active and stable when turned.
    {
        auto renderStrip = [] (int color, float knob)
        {
            ChannelStrip ch;
            ch.prepare (sr, block);
            ch.colorType = color;
            ch.filter = knob;
            std::vector<float> out, l (block), r (block);
            double ph = 0.0;
            for (int b = 0; b < 100; ++b)
            {
                for (int i = 0; i < block; ++i, ph += 330.0 / sr)
                    l[(size_t) i] = r[(size_t) i] = 0.4f * (float) std::sin (juce::MathConstants<double>::twoPi * ph);
                ch.processPreFader (l.data(), r.data(), block, 124.0);
                out.insert (out.end(), l.begin(), l.end());
            }
            return out;
        };
        const auto ref = renderStrip (0, 0.0f);
        bool neutral = true, active = true, stable = true;
        juce::String bad;
        for (int c = 1; c < (int) ChannelStrip::Color::numColors; ++c)
        {
            const auto centre = renderStrip (c, 0.0f);
            neutral = neutral && std::memcmp (centre.data(), ref.data(), ref.size() * sizeof (float)) == 0;
            for (float k : { -0.8f, 0.8f })
            {
                const auto y = renderStrip (c, k);
                double diff = 0.0;
                for (size_t i = 0; i < y.size(); ++i)
                {
                    stable = stable && std::isfinite (y[i]) && std::abs (y[i]) < 4.0f;
                    diff += std::abs (y[i] - ref[i]);
                }
                if (diff / (double) y.size() < 0.005) { active = false; bad << ChannelStrip::colorName ((ChannelStrip::Color) c) << (k < 0 ? "-" : "+") << " "; }
            }
        }
        rep.check (neutral, "Sound Color FX neutros con la perilla al centro");
        rep.check (active && stable, "Sound Color FX actúan a ambos lados y son estables"_u, bad);
    }

    // Limiter: transparent below the ceiling, never above it (true peak).
    {
        MasterLimiter lim;
        lim.prepare (sr, block);
        lim.ceilingDb = -0.5f;
        const int n = (int) sr;
        std::vector<float> l ((size_t) n), r ((size_t) n), inL ((size_t) n);
        for (int i = 0; i < n; ++i)
            inL[(size_t) i] = l[(size_t) i] = r[(size_t) i] = 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * 440.0 * i / sr);
        for (int i = 0; i < n; i += block) lim.process (l.data() + i, r.data() + i, juce::jmin (block, n - i));
        float maxDiff = 0.0f;
        const int lat = lim.latencySamples();
        for (int i = lat; i < n; ++i) maxDiff = juce::jmax (maxDiff, std::abs (l[(size_t) i] - inL[(size_t) (i - lat)]));
        rep.check (maxDiff == 0.0f, "Limitador transparente bajo el techo (bit a bit)",
                   "latencia " + juce::String (lat * 1000.0 / sr, 2) + " ms");
    }
    {
        MasterLimiter lim;
        lim.prepare (sr, block);
        lim.ceilingDb = -0.5f;
        const int n = (int) sr * 2;
        std::vector<float> l ((size_t) n), r ((size_t) n);
        // fs/4 tone at 45° phase: sample peaks are 0.707 of the true (inter-sample) peak.
        for (int i = 0; i < n; ++i)
        {
            const double burst = (i / 4800) % 2 == 0 ? 2.0 : 0.3;   // +6 dB bursts
            l[(size_t) i] = (float) (burst * std::sin (juce::MathConstants<double>::halfPi * i + juce::MathConstants<double>::pi / 4)
                                     + 0.2 * std::sin (juce::MathConstants<double>::twoPi * 60.0 * i / sr));
            r[(size_t) i] = l[(size_t) i];
        }
        for (int i = 0; i < n; i += block) lim.process (l.data() + i, r.data() + i, juce::jmin (block, n - i));

        // Measure the true peak of the output with 8× band-limited interpolation.
        const auto& rs = SincResampler::get();
        float tp = 0.0f;
        for (double p = 100; p < n - 100; p += 0.125)
            tp = juce::jmax (tp, std::abs (rs.interpolate (l.data(), n, p, 1.0)));
        const double tpDb = juce::Decibels::gainToDecibels (tp);
        rep.check (tpDb <= -0.4, "Limitador: true peak de salida "_u + juce::String (tpDb, 2) + " dBTP con entrada +6 dB (techo -0.5)");
    }

    {
        // An isolated hard transient (a kick 12 dB over the ceiling) must not duck the music after it.
        MasterLimiter lim;
        lim.prepare (sr, block);
        lim.ceilingDb = -0.5f;
        const int n = (int) sr;
        std::vector<float> l ((size_t) n), r ((size_t) n);
        const int hit = n / 2, hitLen = (int) (0.003 * sr);
        for (int i = 0; i < n; ++i)
        {
            l[(size_t) i] = 0.4f * (float) std::sin (juce::MathConstants<double>::twoPi * 220.0 * i / sr);
            if (i >= hit && i < hit + hitLen) l[(size_t) i] = (i - hit) % 2 == 0 ? 3.5f : -3.5f;
            r[(size_t) i] = l[(size_t) i];
        }
        for (int i = 0; i < n; i += block) lim.process (l.data() + i, r.data() + i, juce::jmin (block, n - i));
        auto levelDbAt = [&] (double seconds)
        {
            const int from = hit + lim.latencySamples() + (int) (seconds * sr);
            float pk = 0.0f;
            for (int i = from; i < from + (int) (sr / 220.0) + 2 && i < n; ++i) pk = juce::jmax (pk, std::abs (l[(size_t) i]));
            return juce::Decibels::gainToDecibels (pk / 0.4f);
        };
        const float after = levelDbAt (0.25);
        rep.check (after > -0.5f, "Limitador: tras un golpe aislado la música vuelve enseguida (sin bajones)",
                   juce::String (levelDbAt (0.1), 1) + " dB a 100 ms · " + juce::String (after, 1) + " dB a 250 ms");
    }

    // Loudness: EBU Tech 3341 — stereo 1 kHz sine at −23 dBFS reads −23.0 LUFS.
    {
        const float amp = juce::Decibels::decibelsToGain (-23.0f);
        auto t = sineTrack (1000.0, 48000.0, 20.0, amp);
        const double lufs = Analysis::integratedLoudness (t->audio, 48000.0);
        rep.check (std::abs (lufs - (-23.0)) < 0.1, "Medición de sonoridad (EBU 3341): "_u + juce::String (lufs, 2) + " LUFS");
    }
}

int runAudioDeviceTest (const juce::File& usbRoot, const juce::File& scratch)
{
    auto print = [] (const juce::String& s) { std::cout << s.toRawUTF8() << std::endl; };
    AudioEngine engine;
    engine.masterDb = -24.0f;
    engine.autoGain = false;
    engine.initialiseDevice (nullptr);
    juce::Thread::sleep (800);

    auto* dev = engine.getDeviceManager().getCurrentAudioDevice();
    if (dev == nullptr) { print ("Sin dispositivo de audio: " + engine.getStatusDetail()); return 1; }
    print ("Dispositivo: " + dev->getName() + " · "_u + juce::String (dev->getCurrentSampleRate(), 0) + " Hz · buffer "_u
           + juce::String (dev->getCurrentBufferSizeSamples()) + " · latencia "_u + juce::String (engine.getOutputLatencyMs(), 1) + " ms");

    double peakCpu = 0.0;
    const int xrunStart = juce::jmax (0, engine.getXRunCount());
    auto watch = [&] (int ms)
    {
        for (int t = 0; t < ms; t += 50)
        {
            juce::Thread::sleep (50);
            peakCpu = juce::jmax (peakCpu, engine.getCpuUsage());
        }
    };

    // Phase A: test tone through the real device with loops and hot-cue jumps; recorded for click analysis.
    auto tone = sineTrack (1000.0, 44100.0, 30.0, 0.5f);
    tone->setGrid (BeatGrid { 123.0, 0.0 });
    auto& d1 = engine.deck (0);
    d1.setTrack (tone);
    engine.channel (0).fader = 1.0f;
    engine.crossfader = 0.0f;

    const auto recFile = scratch.getChildFile ("audio-test.wav");
    recFile.deleteFile();
    engine.recorder().start (recFile, dev->getCurrentSampleRate());
    d1.setPlaying (true);
    watch (1000);
    d1.setAutoLoop (0.25);   watch (1500);
    d1.exitLoop();           watch (300);
    for (int i = 0; i < 6; ++i) { d1.seek (2.0 + i * 0.731); watch (250); }
    d1.setPlaying (false);
    watch (300);
    engine.recorder().stop();
    d1.setTrack (nullptr);

    // Analyse the recording: clicks (2nd-difference spikes) and gaps (unexpected silence).
    {
        std::unique_ptr<juce::AudioFormatReader> rd (engine.getFormatManager().createReaderFor (recFile));
        if (rd != nullptr)
        {
            juce::AudioBuffer<float> buf (1, (int) rd->lengthInSamples);
            rd->read (&buf, 0, buf.getNumSamples(), 0, true, false);
            const float* y = buf.getReadPointer (0);
            const int n = buf.getNumSamples();
            const double w = juce::MathConstants<double>::twoPi * 1000.0 / rd->sampleRate;
            float amp = 0.0f;
            for (int i = 0; i < n; ++i) amp = juce::jmax (amp, std::abs (y[i]));
            const float clean = amp * (float) (w * w);
            float worst = 0.0f;
            int gaps = 0, run = 0;
            const int start = (int) (rd->sampleRate * 0.1), stop = n - (int) (rd->sampleRate * 0.5);
            for (int i = start; i < stop; ++i)
            {
                worst = juce::jmax (worst, std::abs (y[i + 1] - 2.0f * y[i] + y[i - 1]));
                run = std::abs (y[i]) < amp * 0.01f ? run + 1 : 0;
                if (run == (int) (rd->sampleRate * 0.002)) ++gaps;   // ≥ 2 ms of silence mid-tone
            }
            print ("Grabación de salida: "_u + juce::String (n / rd->sampleRate, 1) + " s · peor salto x"_u
                   + juce::String (clean > 0 ? worst / clean : 0.0f, 1) + " (un clic real da ~x100) · huecos de silencio: "_u + juce::String (gaps));
        }
    }

    // Phase B: two real tracks with key lock + pitch + key shift (worst-case DSP load).
    juce::String err;
    auto ex = usbRoot.isDirectory() ? UsbExport::load (usbRoot, err) : nullptr;
    int loaded = 0;
    for (size_t i = 0; ex != nullptr && i < ex->tracks.size() && loaded < 2; i += 997)
    {
        const auto f = ex->fileFor (ex->tracks[i]);
        if (! f.existsAsFile()) continue;
        std::unique_ptr<juce::AudioFormatReader> reader (engine.getFormatManager().createReaderFor (f));
        if (reader == nullptr) continue;
        auto lt = std::make_shared<LoadedTrack>();
        lt->sampleRate = reader->sampleRate;
        const int len = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * 60));
        lt->audio.setSize (2, len);
        reader->read (&lt->audio, 0, len, (juce::int64) (reader->sampleRate * 30) < reader->lengthInSamples - len ? (juce::int64) (reader->sampleRate * 30) : 0, true, reader->numChannels > 1);
        auto& d = engine.deck (loaded);
        d.setTrack (lt);
        d.setKeyLock (true);
        d.setPitchRange (0.16);
        d.setPitch (loaded == 0 ? 0.06 : -0.04);
        d.setKeyShift (loaded == 0 ? 0 : 1);
        engine.channel (loaded).fader = 0.8f;
        d.setPlaying (true);
        print ("Deck " + juce::String (loaded + 1) + ": " + f.getFileName() + "  (key lock, pitch "
               + juce::String (d.getPitch() * 100.0, 1) + " %, tono " + juce::String (d.getKeyShift()) + ")");
        ++loaded;
    }
    if (loaded > 0)
    {
        watch (7000);
        const double p1 = engine.deck (0).getPosition();
        watch (1000);
        const double advanced = engine.deck (0).getPosition() - p1;
        print ("Avance del deck 1 en 1 s de reloj: " + juce::String (advanced, 3) + " s de tema (esperado 1.060 con +6 %)");
    }

    const int xruns = juce::jmax (0, engine.getXRunCount()) - xrunStart;
    print ("Cortes (xruns): " + juce::String (xruns) + " · carga DSP pico: "_u + juce::String (peakCpu * 100.0, 1) + " %");
    for (int d = 0; d < 2; ++d) engine.deck (d).setPlaying (false);
    juce::Thread::sleep (200);
    return xruns == 0 ? 0 : 1;
}

int runAnalyzerBenchmark (const juce::File& usbRoot, int count, const juce::File& reportFile)
{
    auto print = [] (const juce::String& s) { std::cout << s.toRawUTF8() << std::endl; };
    juce::String err;
    auto ex = UsbExport::load (usbRoot, err);
    if (ex == nullptr) { print (err); return 1; }

    // Spread the sample over the whole collection (deterministic).
    std::vector<size_t> picks;
    const size_t stride = std::max<size_t> (1, ex->tracks.size() / (size_t) count);
    for (size_t i = 0; i < ex->tracks.size() && (int) picks.size() < count; i += stride)
        picks.push_back (i);

    struct Row { juce::String name, genre; double rbBpm, omBpm, rbFirst, omFirst, rbBar; bool variable; double secs; juce::String fmt; juce::String path; int lead = 0; double rbAlign = 0.0; Analysis::GridQuality q; double cueMs = 1.0e9; };
    std::vector<Row> rows (picks.size());
    std::atomic<int> done { 0 };
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    {
        juce::ThreadPool pool (juce::ThreadPoolOptions{}.withNumberOfThreads (8));
        for (size_t k = 0; k < picks.size(); ++k)
            pool.addJob ([&, k]
            {
                const auto& t = ex->tracks[picks[k]];
                Row r { t.artist + " - " + t.title, t.genre, 0, 0, 0, 0, 0, false, 0, {}, ex->fileFor (t).getFullPathName() };
                {
                    // Format + gapless header (read-only peek at the first 8 KB).
                    const auto file = ex->fileFor (t);
                    r.fmt = file.getFileExtension().toLowerCase();
                    juce::FileInputStream in (file);
                    if (in.openedOk())
                    {
                        juce::MemoryBlock head;
                        in.readIntoMemoryBlock (head, 8192);
                        const auto txt = juce::String::fromUTF8 ((const char*) head.getData(), (int) head.getSize());
                        const char* hd = (const char*) head.getData();
                        auto has = [&] (const char* tag) { for (size_t i = 0; i + 4 < head.getSize(); ++i) if (std::memcmp (hd + i, tag, 4) == 0) return true; return false; };
                        r.fmt << (has ("LAME") ? "+lame" : "") << (has ("Xing") || has ("Info") ? "+xing" : "");
                        juce::ignoreUnused (txt);
                    }
                }
                const auto an = UsbExport::readAnalysis (*ex, t);
                r.rbBpm = an.grid.bpm;
                r.rbFirst = an.grid.firstBeatSeconds;
                r.rbBar = an.grid.firstBeatSeconds;
                r.variable = an.tempoVariation > 0.5;
                std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (ex->fileFor (t)));
                if (rd != nullptr && r.rbBpm > 0)
                {
                    const int lead = std::getenv ("OPENMIX_RAW_TIMELINE") != nullptr ? 0 : Analysis::mp3TrimmedLeadSamples (ex->fileFor (t));
                    r.lead = Analysis::mp3TrimmedLeadSamples (ex->fileFor (t));
                    const int pad = juce::jmax (0, lead), skip = juce::jmax (0, -lead), len = (int) rd->lengthInSamples;
                    juce::AudioBuffer<float> buf ((int) std::min (2u, rd->numChannels), len - skip + pad);
                    buf.clear();
                    rd->read (&buf, pad, len - skip, skip, true, buf.getNumChannels() > 1);
                    const auto t0 = juce::Time::getMillisecondCounterHiRes();
                    const auto g = Analysis::detectBeatGrid (buf, rd->sampleRate);
                    r.q = Analysis::evaluateGrid (buf, rd->sampleRate, g);
                    r.secs = (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0;
                    r.omBpm = g.bpm;
                    r.omFirst = g.firstBeatSeconds;
                    // Auto cue's first sound (same rule as Deck) against the nearest grid line.
                    const auto w = Analysis::computeWaveform (buf, rd->sampleRate);
                    for (int f = 0; f < w.numFrames(); ++f)
                        if (juce::jmax (w.low[(size_t) f], w.mid[(size_t) f], w.high[(size_t) f]) > 4)
                        {
                            const double c = (double) f / WaveformData::framesPerSecond;
                            if (g.isValid())
                            {
                                const double b = g.timeOfBeat (std::round (g.beatAt (c)));
                                if (std::abs (b - c) < g.beatLengthSeconds() * 0.5) r.cueMs = (b - c) * 1000.0;   // + = grid after the sound
                            }
                            break;
                        }
                }
                rows[k] = r;
                ++done;
            });
        while (done.load() < (int) picks.size()) juce::Thread::sleep (200);
    }

    int n = 0, exact = 0, octave = 0, wrong = 0, none = 0, phaseOk = 0, barOk = 0, varN = 0;
    double totalSecs = 0;
    juce::String report = "rb_bpm\tom_bpm\tphase_ms\tbar_ok\tvariable\tfmt\tgenre\ttrack\tbar_off\n";
    for (auto& r : rows)
    {
        if (r.rbBpm <= 0) continue;
        ++n; totalSecs += r.secs;
        if (r.variable) ++varN;
        juce::String cls;
        double phaseMs = -1, barOff = -1;
        bool bar = false;
        if (r.omBpm <= 0) { ++none; cls = "none"; }
        else if (std::abs (r.omBpm - r.rbBpm) <= 0.1)
        {
            ++exact;
            const double beat = 60.0 / r.rbBpm;
            double d = std::fmod (r.omFirst - r.rbFirst, beat);
            if (d > beat / 2) d -= beat;
            if (d < -beat / 2) d += beat;
            phaseMs = d * 1000.0;                       // signed: + means OpenMix is late
            if (std::abs (phaseMs) <= 20.0) ++phaseOk;
            barOff = std::fmod (std::round ((r.omFirst - r.rbBar) / beat) + 400.0, 4.0);
            bar = barOff == 0.0;                        // the same hit is the "1" (phase is measured apart)
            if (bar) ++barOk;
        }
        else if (std::abs (r.omBpm * 2 - r.rbBpm) <= 0.2 || std::abs (r.omBpm / 2 - r.rbBpm) <= 0.1
                 || std::abs (r.omBpm * 1.5 - r.rbBpm) <= 0.2 || std::abs (r.omBpm / 1.5 - r.rbBpm) <= 0.2) ++octave;
        else ++wrong;
        report << juce::String (r.rbBpm, 2) << "\t" << juce::String (r.omBpm, 2) << "\t" << juce::String (phaseMs, 1) << "\t"
               << (bar ? "1" : "0") << "\t" << (r.variable ? "1" : "0") << "\t" << r.fmt << "\t" << r.genre << "\t" << r.name << "\t" << juce::String (barOff, 0) << "\t" << r.path << "\t" << juce::String (r.rbFirst, 4) << "\t" << r.lead << "\t" << juce::String (r.q.offsetMs, 1) << "\t" << juce::String (r.q.spreadMs, 1) << "\t" << juce::String (r.q.driftMs, 1) << "\t" << r.q.hits << "\t" << juce::String (r.q.startMs, 1) << "\t" << juce::String (r.cueMs, 1) << "\n";
    }
    reportFile.replaceWithText (report);

    auto pct = [n] (int v) { return juce::String (100.0 * v / juce::jmax (1, n), 1) + " %"; };
    print ("Temas comparados: " + juce::String (n) + " (tempo variable según el pendrive: "_u + juce::String (varN) + ")");
    print ("BPM igual al del pendrive (±0.1): "_u + pct (exact));
    print ("Error de octava (×2, ÷2, ×1.5): "_u + pct (octave));
    print ("BPM distinto: " + pct (wrong) + " · sin BPM: "_u + pct (none));
    print ("Fase de la grilla a ≤20 ms (de los BPM iguales): "_u + juce::String (100.0 * phaseOk / juce::jmax (1, exact), 1) + " %");
    print ("Compás (beat 1) igual (de los BPM iguales): "_u + juce::String (100.0 * barOk / juce::jmax (1, exact), 1) + " %");
    print ("Tiempo medio de análisis: "_u + juce::String (totalSecs / juce::jmax (1, n), 2) + " s por tema");
    return 0;
}

int gridDebug (const juce::File& usbRoot, const juce::String& name)
{
    juce::String err;
    auto ex = UsbExport::load (usbRoot, err);
    if (ex == nullptr) { std::cout << err << std::endl; return 1; }
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    for (auto& t : ex->tracks)
    {
        const auto file = ex->fileFor (t);
        if (! file.getFileName().containsIgnoreCase (name)) continue;
        const auto an = UsbExport::readAnalysis (*ex, t);
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (file));
        if (rd == nullptr || ! an.grid.isValid()) continue;
        const int lead = Analysis::mp3TrimmedLeadSamples (file);
        const int pad = juce::jmax (0, lead), skip = juce::jmax (0, -lead), len = (int) rd->lengthInSamples;
        juce::AudioBuffer<float> buf ((int) std::min (2u, rd->numChannels), len - skip + pad);
        buf.clear();
        rd->read (&buf, pad, len - skip, skip, true, buf.getNumChannels() > 1);
        std::cout << file.getFileName() << "  |  rekordbox " << an.grid.bpm << " BPM @ " << an.grid.firstBeatSeconds << " s" << std::endl
                  << Analysis::debugGrid (buf, rd->sampleRate, an.grid) << std::endl
                  << "-- reacomodada al cargar en OpenMix:" << std::endl
                  << Analysis::debugGrid (buf, rd->sampleRate, Analysis::alignGridToKicks (buf, rd->sampleRate, an.grid)) << std::endl;
        return 0;
    }
    std::cout << "no encontrado" << std::endl;
    return 1;
}

int inspectUsbExport (const juce::File& root)
{
    auto print = [] (const juce::String& s) { std::cout << s.toRawUTF8() << std::endl; };

    auto fingerprint = [&root]
    {
        juce::StringArray fp;
        for (const auto& e : juce::RangedDirectoryIterator (root.getChildFile (UsbExport::exportFolder), true, "*", juce::File::findFilesAndDirectories))
            fp.add (e.getFile().getRelativePathFrom (root) + "|" + juce::String (e.getFileSize()) + "|"
                    + juce::String (e.getModificationTime().toMilliseconds()));
        fp.sort (false);
        return fp;
    };

    const auto before = fingerprint();
    print ("Archivos en la carpeta del export: " + juce::String (before.size()));

    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    juce::String err;
    auto ex = UsbExport::load (root, err);
    if (ex == nullptr) { print ("ERROR: " + err); return 1; }
    print ("export.pdb: " + juce::String (ex->tracks.size()) + " pistas, " + juce::String (ex->playlists.size())
           + juce::String::fromUTF8 (" playlists/carpetas, leído en ")
           + juce::String ((int) (juce::Time::getMillisecondCounterHiRes() - t0)) + " ms");

    int missing = 0, withKey = 0, withBpm = 0, withAnlz = 0;
    for (auto& t : ex->tracks)
    {
        if (! ex->fileFor (t).existsAsFile()) ++missing;
        if (UsbExport::keyToCamelot (t.key).isNotEmpty()) ++withKey;
        if (t.bpm > 0) ++withBpm;
        if (t.analyzePath.isNotEmpty()) ++withAnlz;
    }
    print ("Archivos faltantes: " + juce::String (missing) + " · con BPM: "_u + juce::String (withBpm) + " · con key: "_u
           + juce::String (withKey) + juce::String::fromUTF8 (" · con análisis: ") + juce::String (withAnlz));

    print ("\n-- Playlists (primeras 25)");
    std::function<void (int, int)> tree = [&] (int parent, int depth)
    {
        int shown = 0;
        for (auto& p : ex->playlists)
        {
            if (p.parentId != parent || shown++ > 25) continue;
            print (juce::String::repeatedString ("   ", depth) + (p.isFolder ? "[+] " : " -  ") + p.name
                   + (p.isFolder ? juce::String() : "  (" + juce::String ((int) p.trackIds.size()) + ")"));
            if (p.isFolder && depth < 3) tree (p.id, depth + 1);
        }
    };
    tree (0, 0);

    print ("\n-- Muestra de pistas");
    for (size_t i = 0; i < std::min<size_t> (8, ex->tracks.size()); ++i)
    {
        const auto& t = ex->tracks[i * (ex->tracks.size() / std::min<size_t> (8, ex->tracks.size()))];
        const auto an = UsbExport::readAnalysis (*ex, t);
        int hot = 0;
        for (auto c : an.hotCues) if (c >= 0) ++hot;
        print (t.artist + " - " + t.title + " | " + juce::String (t.bpm, 2) + " BPM | key " + t.key + " (" + UsbExport::keyToCamelot (t.key)
               + ") | grid " + (an.grid.isValid() ? juce::String (an.grid.bpm, 2) + " @ " + juce::String (an.grid.firstBeatSeconds, 3) + "s" : "—"_u)
               + " | hot cues " + juce::String (hot) + " | cue " + (an.cuePoint >= 0 ? juce::String (an.cuePoint, 2) + "s" : "—"_u)
               + (ex->fileFor (t).existsAsFile() ? "" : "  [FALTA ARCHIVO]"));
    }

    // Cue statistics over the whole export (reads ANLZ files only).
    {
        int withHot = 0, withMem = 0, withLoop = 0, scanned = 0;
        juce::String example;
        for (auto& t : ex->tracks)
        {
            const auto an = UsbExport::readAnalysis (*ex, t);
            ++scanned;
            bool h = false, l = false;
            for (auto c : an.hotCues) h = h || c >= 0;
            for (auto [a, b] : an.hotLoops) l = l || b > a;
            withHot += h; withLoop += l; withMem += an.cuePoint >= 0;
            if (h && example.isEmpty())
            {
                example = t.artist + " - " + t.title + ":";
                for (int k = 0; k < 8; ++k)
                    if (an.hotCues[(size_t) k] >= 0) example << " " << juce::String::charToString ((juce::juce_wchar) ('A' + k)) << "=" << juce::String (an.hotCues[(size_t) k], 2) << "s";
            }
        }
        print ("\nCues en " + juce::String (scanned) + " pistas: con hot cues " + juce::String (withHot) + ", con memory cue "
               + juce::String (withMem) + ", con hot loops " + juce::String (withLoop));
        if (example.isNotEmpty()) print ("Ejemplo: " + example);
    }

    // Decode + play one real track from the stick.
    AudioEngine engine;
    for (auto& t : ex->tracks)
    {
        const auto f = ex->fileFor (t);
        if (! f.existsAsFile()) continue;
        std::unique_ptr<juce::AudioFormatReader> reader (engine.getFormatManager().createReaderFor (f));
        if (reader == nullptr) { print ("No se pudo decodificar: " + f.getFileName()); continue; }
        auto lt = std::make_shared<LoadedTrack>();
        lt->sampleRate = reader->sampleRate;
        const int len = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * 20));
        lt->audio.setSize (2, len);
        reader->read (&lt->audio, 0, len, 0, true, reader->numChannels > 1);
        auto& d = engine.deck (0);
        d.prepare (sr);
        d.setTrack (lt);
        d.setPlaying (true);
        run (d, 1.0);
        print (juce::String::fromUTF8 ("\nReproducción de prueba: ") + f.getFileName() + " → "_u + juce::String (d.getPosition(), 2) + " s avanzados");
        d.setTrack (nullptr);
        break;
    }

    const auto after = fingerprint();
    const bool same = before == after;
    print (same ? juce::String::fromUTF8 ("\nOK: ningún archivo del export cambió (") + juce::String (after.size()) + " archivos comparados)"
                : juce::String ("\nATENCION: hubo cambios en el export"));
    return same ? 0 : 1;
}

/** Diagnostic for minimum requirements: how long each heavy job takes on this machine with one
    track (decode, library analysis, Beat This!, deck load, live audio, stems) and how much faster
    than real time the audio engine runs. */
int runPerfTest (const juce::File& audio, bool withStems)
{
    AudioEngine engine;
    auto now = [] { return juce::Time::getMillisecondCounterHiRes() / 1000.0; };
    double t0 = now();
    std::unique_ptr<juce::AudioFormatReader> reader (AudioEngine::openAudio (engine.getFormatManager(), audio));
    if (reader == nullptr) { std::cout << "No se pudo leer el audio" << std::endl; return 1; }
    auto t = std::make_shared<LoadedTrack>();
    t->file = audio;
    t->sampleRate = reader->sampleRate;
    const int len = (int) reader->lengthInSamples;
    t->audio.setSize (2, len);
    reader->read (&t->audio, 0, len, 0, true, true);
    const double minutes = len / reader->sampleRate / 60.0;
    const double tDecode = now() - t0;

    // Library analysis (what runs in the background for every track): ~11 kHz mono, grid and key.
    t0 = now();
    const int factor = juce::jmax (1, (int) std::floor (reader->sampleRate / 11025.0));
    juce::AudioBuffer<float> mono (1, len / factor);
    for (int i = 0; i < mono.getNumSamples(); ++i)
    {
        float acc = 0;
        for (int k = 0; k < factor; ++k) acc += 0.5f * (t->audio.getSample (0, i * factor + k) + t->audio.getSample (1, i * factor + k));
        mono.setSample (0, i, acc / (float) factor);
    }
    const double rateLow = reader->sampleRate / factor;
    const double tDecim = now() - t0;
    t0 = now();
    const auto act = BeatThis::analyse (mono, rateLow);
    const double tBeatThis = now() - t0;
    t0 = now();
    const auto grid = Analysis::detectBeatGrid (mono, rateLow);     // includes Beat This! when available
    const double tGrid = now() - t0;
    t0 = now();
    const auto key = Analysis::detectKey (mono, rateLow);
    const double tKey = now() - t0;

    // Deck load extras (full rate): waveform, loudness, peaks.
    t0 = now();
    t->wave = Analysis::computeWaveform (t->audio, t->sampleRate);
    t->loudnessLufs = Analysis::integratedLoudness (t->audio, t->sampleRate);
    t->truePeakDb = Analysis::truePeakDb (t->audio);
    const double tLoad = now() - t0;
    t->setGrid (grid);

    // Live audio: N decks playing at +3 % (key lock on), 20 s of output, one thread.
    auto engineLoad = [&] (int decks, bool keyLock)
    {
        std::vector<std::unique_ptr<Deck>> d;
        for (int i = 0; i < decks; ++i)
        {
            d.push_back (std::make_unique<Deck> (i));
            d.back()->prepare (44100.0);
            d.back()->setTrack (t);
            d.back()->setKeyLock (keyLock);
            d.back()->setPitch (0.03);
            d.back()->setPlaying (true);
        }
        std::vector<float> l (512), r (512);
        const int blocks = (int) (20.0 * 44100.0 / 512);
        const double s0 = now();
        for (int b = 0; b < blocks; ++b)
            for (auto& x : d) x->render (l.data(), r.data(), 512);
        return (now() - s0) / 20.0;           // fraction of real time used
    };
    const double e2 = engineLoad (2, false), e2k = engineLoad (2, true), e4k = engineLoad (4, true);

    const bool bt = ! act.empty();
    const double analysis = tDecode + tDecim + tGrid + tKey;
    std::cout << juce::String ("Tema: " + audio.getFileName() + " (" + juce::String (minutes, 2) + " min)").toRawUTF8() << std::endl
              << "Decodificar:            " << juce::String (tDecode, 2) << " s" << std::endl
              << "Grilla (con " << (bt ? "Beat This!" : "solo DSP, sin Beat This!") << "): " << juce::String (tGrid, 2) << " s"
              << (bt ? "  (la red sola: " + juce::String (tBeatThis, 2) + " s)" : juce::String()) << std::endl
              << "Tonalidad:              " << juce::String (tKey, 2) << " s" << std::endl
              << "ANALISIS DE BIBLIOTECA: " << juce::String (analysis, 2) << " s por tema  ("
              << juce::String (analysis / minutes, 2) << " s por minuto de audio)" << std::endl
              << "Carga al deck (onda, loudness, picos): " << juce::String (tLoad, 2) << " s" << std::endl
              << "Audio en vivo (un nucleo): 2 decks " << juce::String (e2 * 100.0, 1) << " %, 2 decks con key lock "
              << juce::String (e2k * 100.0, 1) << " %, 4 decks con key lock " << juce::String (e4k * 100.0, 1) << " %" << std::endl;
    juce::ignoreUnused (key);

    if (withStems && StemSeparator::runtimeAvailable())
    {
        auto& sep = engine.stemSeparator();
        for (auto mode : { StemMode::fast, StemMode::quality })
        {
            if (! sep.modelInstalled (mode)) continue;
            const double s0 = now();
            double first = -1.0;
            auto st = sep.separate (t, mode, [] { return 30.0; });
            while (! st->isComplete() && ! st->hasFailed())
            {
                juce::Thread::sleep (5);
                if (first < 0.0 && st->readyAt (30.0 * StemData::rate)) first = now() - s0;
            }
            std::cout << "Stems " << (mode == StemMode::fast ? "RAPIDO" : "CALIDAD") << ": primer tramo " << juce::String (first, 2)
                      << " s, tema entero " << juce::String (now() - s0, 2) << " s" << std::endl;
        }
    }
    return 0;
}

int runStemsTest (const juce::File& audio, bool fast, const juce::File& outDir)
{
    AudioEngine engine;
    const auto t = decode (engine, audio);
    if (t == nullptr) { std::cout << "No se pudo leer el audio" << std::endl; return 1; }
    if (! StemSeparator::runtimeAvailable()) { std::cout << StemSeparator::runtimeError() << std::endl; return 1; }
    auto& sep = engine.stemSeparator();
    const auto mode = fast ? StemMode::fast : StemMode::quality;
    if (! sep.modelInstalled (mode))
    {
        std::cout << "Bajando el modelo (" << sep.downloadSize (mode) / 1000000 << " MB)..." << std::endl;
        const double d0 = juce::Time::getMillisecondCounterHiRes();
        sep.install (mode, nullptr, nullptr);
        while (sep.isInstalling()) juce::Thread::sleep (50);
        std::cout << "Descarga terminada en " << (juce::Time::getMillisecondCounterHiRes() - d0) / 1000.0 << " s" << std::endl;
    }
    if (! sep.modelInstalled (mode)) { std::cout << "Falta el modelo en " << StemSeparator::folder().getFullPathName() << std::endl; return 1; }
    const double t0 = juce::Time::getMillisecondCounterHiRes();
    double first = -1.0;
    auto st = sep.separate (t, mode, [] { return 30.0; });
    while (! st->isComplete() && ! st->hasFailed())
    {
        juce::Thread::sleep (5);
        if (first < 0.0 && st->readyAt (30.0 * StemData::rate)) first = juce::Time::getMillisecondCounterHiRes() - t0;
    }
    if (st->hasFailed()) { std::cout << st->getError() << std::endl; return 1; }
    const double total = (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0;
    std::cout << (fast ? "Rapido" : "Calidad") << ": el segundo 30 listo en " << first / 1000.0 << " s, tema entero ("
              << t->lengthSeconds() / 60.0 << " min) en " << total << " s" << std::endl;
    if (outDir != juce::File())
    {
        outDir.createDirectory();
        const char* names[] { "vocals", "drums", "bass" };
        juce::WavAudioFormat wav;
        for (int p = 0; p < StemData::numStored; ++p)
        {
            auto f = outDir.getChildFile (juce::String (names[p]) + ".wav");
            f.deleteFile();
            std::unique_ptr<juce::OutputStream> os (f.createOutputStream().release());
            if (auto w = std::unique_ptr<juce::AudioFormatWriter> (wav.createWriterFor (os.get(), StemData::rate, 2, 32, {}, 0)))
            {
                os.release();
                w->writeFromAudioSampleBuffer (st->parts[(size_t) p], 0, st->n);
            }
        }
    }
    return 0;
}

/** Diagnostic: what auto-gain does to every track of a folder: loudness, peak, the gain it applies
    and how hard one deck alone (fader up, nothing else) drives the master limiter. */
int runGridCompare (const juce::File& tsv, const juce::File& reportFile)
{
    // Each line: file, BPM and first beat (ms) of a reference grid (e.g. rekordbox's own analysis).
    // Same timeline as the reference: MP3 decoder delay handled like the USB benchmark.
    struct Row { juce::File file; double refBpm = 0, refFirst = 0, bpm = 0, first = 0, refKick = 0, kick = 0; bool ok = false; };
    std::vector<Row> rows;
    for (auto& line : juce::StringArray::fromLines (tsv.loadFileAsString()))
    {
        auto c = juce::StringArray::fromTokens (line, "\t", "");
        if (c.size() < 3 || c[1].getDoubleValue() <= 0) continue;
        Row r; r.file = juce::File (c[0]); r.refBpm = c[1].getDoubleValue(); r.refFirst = c[2].getDoubleValue() / 1000.0;
        if (c.size() >= 6 && c[5].getIntValue() > 1) continue;        // variable tempo in the reference: skip
        rows.push_back (r);
    }
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::atomic<int> done { 0 };
    {
        juce::ThreadPool pool (juce::ThreadPoolOptions{}.withNumberOfThreads (8));
        for (auto& r : rows)
            pool.addJob ([&fm, &done, &r]
            {
                std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (r.file));
                if (rd != nullptr)
                {
                    const int lead = Analysis::mp3TrimmedLeadSamples (r.file, *rd);
                    const int pad = juce::jmax (0, lead), skip = juce::jmax (0, -lead), len = (int) rd->lengthInSamples;
                    juce::AudioBuffer<float> buf ((int) std::min (2u, rd->numChannels), len - skip + pad);
                    buf.clear();
                    rd->read (&buf, pad, len - skip, skip, true, buf.getNumChannels() > 1);
                    const auto g = Analysis::detectBeatGrid (buf, rd->sampleRate);
                    r.bpm = g.bpm; r.first = g.firstBeatSeconds; r.ok = g.isValid();
                    r.kick = Analysis::kickStartOffsetMs (buf, rd->sampleRate, g);
                    r.refKick = Analysis::kickStartOffsetMs (buf, rd->sampleRate, { r.refBpm, r.refFirst });
                }
                ++done;
            });
        while (done.load() < (int) rows.size()) juce::Thread::sleep (200);
    }
    int n = 0, same = 0, w5 = 0, w10 = 0, w20 = 0;
    std::vector<double> diffs, refKicks, kicks;
    juce::String report = "diff_ms\tom_bpm\trb_bpm\tom_kick\trb_kick\tfile\n";
    for (auto& r : rows)
    {
        if (! r.ok) continue;
        ++n;
        if (std::abs (r.bpm - r.refBpm) > 0.06) { report << "bpm\t" << r.bpm << "\t" << r.refBpm << "\t\t\t" << r.file.getFileName() << "\n"; continue; }
        ++same;
        const double beat = 60.0 / r.refBpm;
        double d = std::fmod (r.first - r.refFirst, beat);
        if (d > beat / 2) d -= beat;
        if (d < -beat / 2) d += beat;
        const double ms = d * 1000.0;          // + = OpenMix's line later than the reference
        diffs.push_back (ms);
        refKicks.push_back (r.refKick); kicks.push_back (r.kick);
        if (std::abs (ms) <= 5) ++w5;
        if (std::abs (ms) <= 10) ++w10;
        if (std::abs (ms) <= 20) ++w20;
        report << juce::String (ms, 1) << "\t" << juce::String (r.bpm, 2) << "\t" << juce::String (r.refBpm, 2) << "\t"
               << juce::String (r.kick, 1) << "\t" << juce::String (r.refKick, 1) << "\t" << r.file.getFileName() << "\n";
    }
    reportFile.replaceWithText (report);
    auto med = [] (std::vector<double> v) { if (v.empty()) return 0.0; std::sort (v.begin(), v.end()); return v[v.size() / 2]; };
    auto pct = [] (int a, int b) { return juce::String (100.0 * a / juce::jmax (1, b), 1) + " %"; };
    std::cout << n << " temas; mismo BPM: " << pct (same, n) << std::endl;
    std::cout << "Fase (de los mismos BPM): a 5 ms " << pct (w5, same) << ", a 10 ms " << pct (w10, same) << ", a 20 ms " << pct (w20, same)
              << "; mediana " << juce::String (med (diffs), 1) << " ms (+ = OpenMix mas tarde)" << std::endl;
    std::cout << "Inicio del bombo respecto de la linea: referencia " << juce::String (med (refKicks), 1) << " ms, OpenMix " << juce::String (med (kicks), 1) << " ms" << std::endl;
    return 0;
}

int runGridScan (const juce::File& folder, int maxTracks, double refBpm, double refFirstMs)
{
    // For each track: OpenMix's grid against the real start of the kicks (low band, 10 % of each hit),
    // the drawn start of the hits, how far each hit wanders from the median (spread) and drift from the
    // first third to the last. Two decks in sync line up their grids, so what matters is that the line
    // sits on the start of the hit the same way in every track.
    AudioEngine engine;
    if (folder.existsAsFile())
    {
        const auto t = decode (engine, folder);
        if (t == nullptr) return 1;
        std::cout << Analysis::debugGrid (t->audio, t->sampleRate, refBpm > 0 ? BeatGrid { refBpm, refFirstMs / 1000.0 } : t->grid()).toRawUTF8() << std::endl;
        const auto g = t->grid();
        std::cout << "Grilla: " << g.bpm << " BPM, beat 0 en " << g.firstBeatSeconds << " s" << std::endl;
        if (g.isVariable())
            for (size_t i = 0; i < g.anchors->size(); ++i)
            {
                const auto& a = (*g.anchors)[i];
                std::cout << "  " << juce::String (a.time, 3) << " s  beat " << a.beat;
                if (i + 1 < g.anchors->size()) std::cout << "  -> " << juce::String (g.bpmAt (a.time + 1.0e-3), 2) << " BPM";
                std::cout << std::endl;
            }
        return 0;
    }
    juce::Array<juce::File> files;
    for (const auto& e : juce::RangedDirectoryIterator (folder, true, "*", juce::File::findFiles))
        if (engine.getFormatManager().findFormatForFileExtension (e.getFile().getFileExtension()) != nullptr)
            files.add (e.getFile());
    files.sort();
    std::vector<double> kicks, drawn;
    int n = 0, bad = 0;
    for (const auto& f : files)
    {
        if (n >= maxTracks) break;
        const auto t = decode (engine, f);
        if (t == nullptr || ! t->grid().isValid()) continue;
        ++n;
        const auto g = t->grid();
        const double kick = Analysis::kickStartOffsetMs (t->audio, t->sampleRate, g);
        const auto q = Analysis::evaluateGrid (t->audio, t->sampleRate, g);
        kicks.push_back (kick);
        if (q.hits >= 32) drawn.push_back (q.offsetMs);
        const bool off = std::abs (kick) > 8.0 || std::abs (q.driftMs) > 8.0 || q.spreadMs > 8.0;
        if (off) ++bad;
        std::cout << (off ? "* " : "  ") << juce::String (g.bpm, 2).paddedLeft (' ', 7) << " BPM  bombo " << juce::String (kick, 1).paddedLeft (' ', 6)
                  << " ms  dibujo " << juce::String (q.offsetMs, 1).paddedLeft (' ', 6) << " ms  dispersion " << juce::String (q.spreadMs, 1).paddedLeft (' ', 5)
                  << " ms  deriva " << juce::String (q.driftMs, 1).paddedLeft (' ', 6) << " ms  golpes " << juce::String (q.hits).paddedLeft (' ', 4)
                  << "  " << f.getFileName().substring (0, 55) << std::endl;
    }
    auto stats = [] (std::vector<double> v, const char* what)
    {
        if (v.empty()) return;
        std::sort (v.begin(), v.end());
        std::cout << what << ": mediana " << juce::String (v[v.size() / 2], 1) << " ms, del 10 al 90 % entre "
                  << juce::String (v[v.size() / 10], 1) << " y " << juce::String (v[v.size() * 9 / 10], 1) << " ms" << std::endl;
    };
    std::cout << n << " temas, " << bad << " con la linea a mas de 8 ms del golpe, dispersos o con deriva" << std::endl;
    stats (kicks, "Inicio del bombo respecto de la linea");
    stats (drawn, "Inicio del golpe dibujado respecto de la linea");
    return 0;
}

int runGainScan (const juce::File& folder, float targetLufs)
{
    AudioEngine engine;
    juce::Array<juce::File> files;
    for (const auto& e : juce::RangedDirectoryIterator (folder, true, "*", juce::File::findFiles))
        if (engine.getFormatManager().findFormatForFileExtension (e.getFile().getFileExtension()) != nullptr)
            files.add (e.getFile());
    files.sort();
    int squashed = 0, n = 0;
    for (const auto& f : files)
    {
        if (n >= 80) break;
        const auto t = decode (engine, f);
        if (t == nullptr) continue;
        ++n;
        const double lufs = Analysis::integratedLoudness (t->audio, t->sampleRate);
        const float peak = juce::jmax (t->audio.getMagnitude (0, 0, t->numSamples()), t->audio.getMagnitude (1, 0, t->numSamples()));
        auto lt = std::make_shared<LoadedTrack>();
        lt->loudnessLufs = lufs;
        lt->truePeakDb = Analysis::truePeakDb (t->audio);
        lt->samplePeakDb = juce::Decibels::gainToDecibels ((double) peak, -100.0);
        engine.autoGainTargetLufs = targetLufs;
        const float trimDb = engine.autoGainTrimFor (*lt);
        const float g = juce::Decibels::decibelsToGain (trimDb);
        MasterLimiter lim;
        lim.prepare (t->sampleRate, block);
        lim.ceilingDb = -0.5f;
        std::vector<float> l (block), r (block);
        double over1 = 0, total = 0, maxRed = 0;
        for (int pos = 0; pos + block <= t->numSamples(); pos += block)
        {
            for (int j = 0; j < block; ++j) { l[(size_t) j] = t->audio.getSample (0, pos + j) * g; r[(size_t) j] = t->audio.getSample (1, pos + j) * g; }
            lim.process (l.data(), r.data(), block);
            const double red = std::abs (lim.drainReductionDb());
            maxRed = juce::jmax (maxRed, red);
            over1 += red > 1.0 ? 1 : 0;
            total += 1;
        }
        const double pct = total > 0 ? 100.0 * over1 / total : 0.0;
        if (pct > 5.0) ++squashed;
        std::cout << juce::String (lufs, 1).paddedLeft (' ', 6) << " LUFS  pico " << juce::String (juce::Decibels::gainToDecibels (peak), 1).paddedLeft (' ', 5)
                  << " dBFS  TP " << juce::String (lt->truePeakDb, 1).paddedLeft (' ', 4) << "  auto-gain " << juce::String (trimDb, 1).paddedLeft (' ', 5) << " dB  limitador >1 dB " << juce::String (pct, 0).paddedLeft (' ', 3)
                  << " %  max " << juce::String (maxRed, 1).paddedLeft (' ', 4) << " dB  " << f.getFileName().substring (0, 50) << std::endl;
    }
    std::cout << n << " temas, " << squashed << " con el limitador actuando mas del 5 % del tiempo con un solo deck (objetivo "
              << juce::String (targetLufs, 0) << " LUFS)" << std::endl;
    return 0;
}

/** Diagnostic: one track through the whole engine (channel, key lock, stem EQ, master, limiter), as the app plays it. */
int runChainTest (const juce::File& audio)
{
    AudioEngine probe;
    const auto t0 = decode (probe, audio);
    if (t0 == nullptr) { std::cout << "No se pudo leer el audio" << std::endl; return 1; }
    auto t = std::const_pointer_cast<LoadedTrack> (t0);
    t->loudnessLufs = Analysis::integratedLoudness (t->audio, t->sampleRate);
    t->truePeakDb = Analysis::truePeakDb (t->audio);
    const float pk = juce::jmax (t->audio.getMagnitude (0, 0, t->numSamples()), t->audio.getMagnitude (1, 0, t->numSamples()));
    t->samplePeakDb = juce::Decibels::gainToDecibels ((double) pk, -100.0);
    std::cout << audio.getFileName() << ": " << juce::String (t->loudnessLufs, 1) << " LUFS, pico " << juce::String (t->samplePeakDb, 1)
              << " dBFS, TP " << juce::String (t->truePeakDb, 1) << " dBTP, " << t->sampleRate << " Hz" << std::endl;
    {
        Deck d (0);
        d.prepare (sr);
        d.setTrack (t);
        d.seek (juce::jmin (30.0, t->lengthSeconds() * 0.15));
        d.setPlaying (true);
        std::vector<float> l (block), r (block);
        float p = 0.0f;
        for (int k = 0; k < (int) (90.0 * sr / block); ++k)
        {
            d.render (l.data(), r.data(), block);
            for (int i = 0; i < block; ++i) p = juce::jmax (p, std::abs (l[(size_t) i]), std::abs (r[(size_t) i]));
        }
        std::cout << "  deck solo (sin canal ni master): pico " << juce::String (juce::Decibels::gainToDecibels (p), 1) << " dBFS" << std::endl;
    }
    struct V { const char* name; bool lock, stemEq; double pitch; };
    for (const V v : { V { "solo", false, false, 0.0 }, V { "key lock", true, false, 0.0 }, V { "EQ de stems", false, true, 0.0 },
                       V { "key lock + EQ de stems", true, true, 0.0 }, V { "key lock + pitch +2 %", true, false, 0.02 }, V { "pitch +2 % sin key lock", false, false, 0.02 }, V { "key lock + pitch -3 %", true, false, -0.03 }, V { "SIN LIMITADOR", false, false, 0.0 }, V { "SIN LIMITADOR NI FX", false, false, 0.0 } })
    {
        AudioEngine eng;
        eng.prepareForTest (sr, block);
        eng.setAutoGainTarget (-9.0f);
        eng.stemEq = v.stemEq;
        if (juce::String (v.name).startsWith ("SIN LIMITADOR"))
        {
            if (juce::String (v.name).contains ("FX"))
                for (int k = 0; k < 3; ++k) eng.deckFx (0, k).enabled = false;
            std::cout << "  fx0 " << (int) eng.deckFx (0, 0).enabled.load() << (int) eng.deckFx (0, 1).enabled.load() << (int) eng.deckFx (0, 2).enabled.load() << std::endl;
            eng.limiter().enabled = false;
            std::cout << "  gain " << eng.channel (0).trimDb.load() << " fader " << eng.channel (0).fader.load() << " master " << eng.masterDb.load()
                      << " xf " << eng.crossfader.load() << std::endl;
        }
        auto& d = eng.deck (0);
        d.setTrack (t);
        eng.setAutoGain (true);
        d.setKeyLock (v.lock);
        d.setPitch (v.pitch);
        d.seek (juce::jmin (30.0, t->lengthSeconds() * 0.15));
        d.setPlaying (true);
        std::vector<float> l (block), r (block);
        float* outs[2] = { l.data(), r.data() };
        double over1 = 0, over3 = 0, total = 0, maxRed = 0;
        float outPk = 0.0f;
        const int blocks = (int) (90.0 * sr / block);
        for (int k = 0; k < blocks; ++k)
        {
            eng.audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, block, {});
            const double red = std::abs (eng.limiter().drainReductionDb());
            maxRed = juce::jmax (maxRed, red);
            over1 += red > 1.0; over3 += red > 3.0; total += 1;
            for (int i = 0; i < block; ++i) outPk = juce::jmax (outPk, std::abs (l[(size_t) i]), std::abs (r[(size_t) i]));
        }
        std::cout << "  " << juce::String (v.name).paddedRight (' ', 24) << " auto-gain " << juce::String (eng.channel (0).autoTrimDb, 1)
                  << " dB · limitador >1 dB " << juce::String (100.0 * over1 / total, 1) << " %, >3 dB " << juce::String (100.0 * over3 / total, 1)
                  << " %, max " << juce::String (maxRed, 1) << " dB · salida pico " << juce::String (juce::Decibels::gainToDecibels (outPk), 1) << " dBFS" << std::endl;
    }
    return 0;
}

/** Diagnostic: how much each part of the deck path changes a real track (key lock, stem EQ, limiter). */
int runQualityTest (const juce::File& audio)
{
    AudioEngine engine;
    const auto t = decode (engine, audio);
    if (t == nullptr) { std::cout << "No se pudo leer el audio" << std::endl; return 1; }
    const double start = juce::jmin (60.0, t->lengthSeconds() * 0.3), secs = 20.0;

    auto renderDeck = [&] (Deck& d, double s)
    {
        std::vector<float> L, R, l (block), r (block);
        const int blocks = (int) std::ceil (s * sr / block);
        for (int i = 0; i < blocks; ++i)
        {
            d.render (l.data(), r.data(), block);
            L.insert (L.end(), l.begin(), l.end());
            R.insert (R.end(), r.begin(), r.end());
        }
        std::vector<float> m (L.size());
        for (size_t i = 0; i < m.size(); ++i) m[i] = 0.5f * (L[i] + R[i]);
        return m;
    };
    auto prepared = [&] (Deck& d, bool lock, double pitch)
    {
        d.prepare (sr);
        d.setTrack (t);
        d.setKeyLock (lock);
        d.setPitchRange (0.16);
        d.setPitch (pitch);
        d.seek (start);
        d.setPlaying (true);
    };
    // Residual of y against x after the best delay and gain (dB below x).
    auto residualDb = [] (const std::vector<float>& x, const std::vector<float>& y)
    {
        const size_t off = (size_t) sr, len = (size_t) (10.0 * sr);
        int bestLag = 0; double best = -1e30;
        for (int lag = 0; lag < 12000; lag += 1)
        {
            double c = 0.0;
            for (size_t i = off; i < off + 48000; i += 4) c += (double) x[i] * y[i + (size_t) lag];
            if (c > best) { best = c; bestLag = lag; }
        }
        double xy = 0, xx = 0;
        for (size_t i = off; i < off + len; ++i) { xy += (double) x[i] * y[i + (size_t) bestLag]; xx += (double) x[i] * x[i]; }
        const double g = xy / juce::jmax (1e-12, xx);
        double e = 0;
        for (size_t i = off; i < off + len; ++i) { const double d = y[i + (size_t) bestLag] - g * x[i]; e += d * d; }
        return 10.0 * std::log10 (juce::jmax (1e-20, e / juce::jmax (1e-12, xx)));
    };
    // Long-term spectrum in octave bands (dB), to compare tone colour when timing differs.
    auto bands = [] (const std::vector<float>& y)
    {
        constexpr int order = 13, N = 1 << order;
        juce::dsp::FFT fft (order);
        std::vector<float> buf ((size_t) N * 2);
        std::vector<double> acc ((size_t) N / 2, 0.0);
        for (size_t s = 0; s + N < y.size(); s += N / 2)
        {
            std::fill (buf.begin(), buf.end(), 0.0f);
            for (int i = 0; i < N; ++i) buf[(size_t) i] = y[s + (size_t) i] * (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / N));
            fft.performFrequencyOnlyForwardTransform (buf.data());
            for (int k = 0; k < N / 2; ++k) acc[(size_t) k] += (double) buf[(size_t) k] * buf[(size_t) k];
        }
        std::vector<double> out;
        for (double f0 = 31.25; f0 < 20000.0; f0 *= 2.0)
        {
            double e = 1e-20;
            for (int k = (int) (f0 * N / sr); k < juce::jmin (N / 2, (int) (f0 * 2.0 * N / sr)); ++k) e += acc[(size_t) k];
            out.push_back (10.0 * std::log10 (e));
        }
        return out;
    };
    auto bandDiff = [&] (const std::vector<float>& a, const std::vector<float>& b)
    {
        const auto x = bands (a), y = bands (b);
        juce::String s;
        double f = 31.25;
        for (size_t i = 0; i < x.size(); ++i, f *= 2.0)
            s << (f >= 1000.0 ? juce::String (f / 1000.0, 0) + "k" : juce::String ((int) f)) << ":" << juce::String (y[i] - x[i], 1) << " ";
        return s;
    };

    const double lufs = Analysis::integratedLoudness (t->audio, t->sampleRate);
    std::cout << "Tema: " << audio.getFileName() << " (" << t->sampleRate << " Hz), desde " << start << " s" << std::endl;

    Deck ref (0), kl (1);
    prepared (ref, false, 0.0);
    prepared (kl, true, 0.0);
    const auto a = renderDeck (ref, secs), b = renderDeck (kl, secs);
    std::cout << "Key lock al 0 %: diferencia con el tema " << juce::String (residualDb (a, b), 1) << " dB" << std::endl;
    std::cout << "  bandas (dB): " << bandDiff (a, b) << std::endl;

    for (double p : { 0.02, -0.04 })
    {
        Deck n (2), k (3);
        prepared (n, false, p);
        prepared (k, true, p);
        const auto yn = renderDeck (n, secs), yk = renderDeck (k, secs);
        std::cout << "Pitch " << p * 100.0 << " %, key lock vs. sin key lock, bandas (dB): " << bandDiff (yn, yk) << std::endl;
    }

    // Stem EQ against the frequency EQ, with the RÁPIDO separation (the model must be installed).
    if (StemSeparator::runtimeAvailable() && engine.stemSeparator().modelInstalled (StemMode::fast))
    {
        auto st = engine.stemSeparator().separate (t, StemMode::fast, [start] { return start; });
        while (! st->isComplete() && ! st->hasFailed()) juce::Thread::sleep (5);
        if (! st->hasFailed())
        {
            Deck s0 (0);
            prepared (s0, false, 0.0);
            s0.setStems (st);
            s0.setStemEq (true, 0.5f, 0.5f, 0.5f);
            const auto c0 = renderDeck (s0, secs);
            std::cout << "EQ de stems al centro: diferencia con el tema " << juce::String (residualDb (a, c0), 1) << " dB" << std::endl;
            struct Case { const char* name; float lo, mi, hi; };
            for (auto c : { Case { "GRAVES al 40 %", 0.4f, 0.5f, 0.5f }, Case { "GRAVES cortado", 0.0f, 0.5f, 0.5f },
                            Case { "MEDIOS al 40 %", 0.5f, 0.4f, 0.5f }, Case { "AGUDOS al 40 %", 0.5f, 0.5f, 0.4f } })
            {
                Deck s (0);
                prepared (s, false, 0.0);
                s.setStems (st);
                s.setStemEq (true, c.lo, c.mi, c.hi);
                const auto y = renderDeck (s, secs);
                std::cout << "EQ de stems, " << c.name << ", bandas (dB): " << bandDiff (a, y) << std::endl;
                // The same knob on the frequency EQ.
                ChannelStrip ch;
                ch.prepare (sr, block);
                ch.eqLow = c.lo; ch.eqMid = c.mi; ch.eqHigh = c.hi;
                Deck f (1);
                prepared (f, false, 0.0);
                std::vector<float> z, l (block), r (block);
                for (int i = 0; i < (int) std::ceil (secs * sr / block); ++i)
                {
                    f.render (l.data(), r.data(), block);
                    ch.processPreFader (l.data(), r.data(), block, 120.0);
                    for (int j = 0; j < block; ++j) z.push_back (0.5f * (l[(size_t) j] + r[(size_t) j]));
                }
                std::cout << "EQ normal,       " << c.name << ", bandas (dB): " << bandDiff (a, z) << std::endl;
            }
        }
    }
    else
        std::cout << "Sin modelo RAPIDO instalado: no se mide el EQ de stems" << std::endl;

    // Master limiter with two decks at full fader: the same track in phase (worst case, +6 dB) and
    // two different parts of it (like two tracks, +3 dB), with and without the mix headroom (−3 dB).
    struct Case { float target; bool sameSection; bool headroom; };
    for (const Case cs : { Case { 0.0f, true, false }, Case { -14.0f, true, false },
                           Case { -9.0f, true, false }, Case { -9.0f, true, true },
                           Case { -9.0f, false, false }, Case { -9.0f, false, true },
                           Case { -6.0f, false, true } })
    {
        const bool ag = cs.target < 0.0f;
        const float trim = (ag ? juce::Decibels::decibelsToGain (juce::jlimit (-12.0f, 6.0f, cs.target - (float) lufs)) : 1.0f)
                         * (cs.headroom ? 1.0f / std::sqrt (2.0f) : 1.0f);
        MasterLimiter lim;
        lim.prepare (sr, block);
        lim.ceilingDb = -0.5f;
        Deck d (0), d2 (1);
        prepared (d, false, 0.0);
        prepared (d2, false, 0.0);
        if (! cs.sameSection) d2.seek (start * 0.5);
        std::vector<float> l (block), r (block), l2 (block), r2 (block);
        double over1 = 0, total = 0, maxRed = 0;
        for (int i = 0; i < (int) std::ceil (secs * sr / block); ++i)
        {
            d.render (l.data(), r.data(), block);
            d2.render (l2.data(), r2.data(), block);
            for (int j = 0; j < block; ++j)
            {
                l[(size_t) j] = (l[(size_t) j] + l2[(size_t) j]) * trim;
                r[(size_t) j] = (r[(size_t) j] + r2[(size_t) j]) * trim;
            }
            lim.process (l.data(), r.data(), block);
            const double red = -lim.drainReductionDb();
            maxRed = juce::jmax (maxRed, std::abs (red));
            over1 += std::abs (red) > 1.0 ? 1 : 0;
            total += 1;
        }
        std::cout << "Limitador, dos decks a fondo (" << (cs.sameSection ? "mismo tramo en fase" : "tramos distintos") << ")"
                  << (ag ? " con auto-gain a " + juce::String (cs.target, 0) + " LUFS" : juce::String (" sin auto-gain"))
                  << (cs.headroom ? " y margen al mezclar" : "")
                  << ": reduce mas de 1 dB el " << juce::String (100.0 * over1 / total, 0) << " % del tiempo, maximo "
                  << juce::String (maxRed, 1) << " dB" << std::endl;
    }
    return 0;
}

int runSelfTest (const juce::File& trackA, const juce::File& trackB, const juce::File& usbRoot)
{
    Report rep;
    AudioEngine engine;

    audioQualityTests (rep);

    std::cout << "== Analysis" << std::endl;
    auto ta = decode (engine, trackA);
    auto tb = decode (engine, trackB);
    if (ta == nullptr || tb == nullptr)
    {
        std::cout << "  cannot decode test tracks" << std::endl;
        return 2;
    }
    rep.check (std::abs (ta->grid().bpm - 124.0) < 0.05, "BPM pista A = 124", juce::String (ta->grid().bpm, 3));
    rep.check (std::abs (tb->grid().bpm - 128.0) < 0.05, "BPM pista B = 128", juce::String (tb->grid().bpm, 3));
    const auto keyA = Analysis::detectKey (ta->audio, ta->sampleRate);
    rep.check (keyA.isNotEmpty(), "Tonalidad detectada pista A", keyA + " = " + Analysis::camelotToMusical (keyA));
    rep.check (Analysis::camelotToMusical ("8A") == "Am" && Analysis::camelotToMusical ("8B") == "C"
               && Analysis::camelotToMusical ("11B") == "A", "Camelot ↔ notación musical"_u);
    rep.check (Analysis::camelotCompatible ("8A", "9A") && Analysis::camelotCompatible ("8A", "8B")
               && ! Analysis::camelotCompatible ("8A", "3B"), "Compatibilidad armónica Camelot"_u);

    auto& d = engine.deck (0);
    d.prepare (sr);
    d.setTrack (ta);
    const double beat = ta->grid().beatLengthSeconds();

    std::cout << "== Transporte" << std::endl;
    d.setPlaying (true);
    run (d, 1.0);
    rep.check (std::abs (d.getPosition() - 1.0) < 0.02, "Play avanza 1 s", juce::String (d.getPosition(), 3));

    d.setReverse (true);
    run (d, 0.5);
    d.setReverse (false);
    rep.check (std::abs (d.getPosition() - 0.5) < 0.03, "Reverse retrocede", juce::String (d.getPosition(), 3));

    std::cout << "== Slip / roll / censor" << std::endl;
    d.seek (ta->grid().timeOfBeat (16));
    run (d, 0.01);
    const double rollStart = d.getPosition();
    d.loopRoll (0.25, true);
    run (d, 1.0);
    rep.check (d.getPosition() < rollStart + 0.25 * beat + 0.02, "Loop roll repite 1/4 de beat", juce::String (d.getPosition() - rollStart, 3));
    d.loopRoll (0.25, false);
    run (d, 0.02);
    rep.check (std::abs (d.getPosition() - (rollStart + 1.02)) < 0.06, "Al soltar el roll sigue como si nada",
               juce::String (d.getPosition() - rollStart, 3) + " s");

    const double cStart = d.getPosition();
    d.setCensor (true);
    run (d, 0.5);
    rep.check (d.getPosition() < cStart, "Censor reproduce al revés"_u, juce::String (d.getPosition() - cStart, 3));
    d.setCensor (false);
    run (d, 0.02);
    rep.check (std::abs (d.getPosition() - (cStart + 0.52)) < 0.06, "Censor retoma donde estaría"_u, juce::String (d.getPosition() - cStart, 3));

    d.setSlip (true);
    const double sStart = d.getPosition();
    d.setReverse (true);
    run (d, 0.5);
    d.setReverse (false);
    run (d, 0.02);
    rep.check (std::abs (d.getPosition() - (sStart + 0.52)) < 0.06, "Slip + reverse retoma la posición"_u, juce::String (d.getPosition() - sStart, 3));
    d.setSlip (false);

    std::cout << "== Scratch / brake" << std::endl;
    const double scStart = d.getPosition();
    d.setScratching (true);
    for (int i = 0; i < 20; ++i) { d.scratchMove (-0.05); run (d, 0.02); }
    d.setScratching (false);
    rep.check (d.getPosition() < scStart + 0.1, "Scratch hacia atrás mueve el playhead"_u, juce::String (d.getPosition() - scStart, 3));

    d.brakeStop();
    run (d, 1.3);
    rep.check (! d.isPlaying(), "Brake detiene el deck");

    std::cout << "== Loops guardados" << std::endl;
    d.setPlaying (true);
    d.setAutoLoop (4);
    run (d, 0.02);           // loops are placed by the audio thread from the exact playhead
    d.saveLoop (0);
    d.exitLoop();
    d.seek (5.0);
    d.triggerSavedLoop (0);
    rep.check (d.isLoopActive() && std::abs (d.getLoopBeats() - 4.0) < 0.01, "Loop guardado se reactiva");

    std::cout << "== Quantize" << std::endl;
    {
        Deck q (0);
        q.prepare (sr);
        q.setTrack (ta);
        const auto g = ta->grid();
        const double beatSec = g.beatLengthSeconds();
        const double sampleBeats = (ta->sampleRate > 0 ? 1.0 / sr : 0.0) / beatSec;   // one output sample, in beats
        auto exactBeat = [&] { return g.beatAt (q.audioPositionSeconds()); };
        auto frac = [] (double b) { return b - std::floor (b); };

        // Hot cue set while paused, slightly after beat 40 → snaps exactly to beat 40.
        q.seek (g.timeOfBeat (40) + 0.012);
        run (q, 0.01);
        q.hotCue (0);
        rep.check (std::abs (g.beatAt (q.getHotCue (0)) - 40.0) < 1e-9, "Cue fijado se ajusta exacto al beat",
                   juce::String ((g.beatAt (q.getHotCue (0)) - 40.0) * beatSec * 1000.0, 4) + " ms");

        // Playing mid-beat at 16.37, press hot cue 1 → lands at 40.37 (+ block advance): beat phase kept.
        q.seek (g.timeOfBeat (16.37));
        q.setPlaying (true);
        run (q, 0.2);
        const double before = exactBeat();
        q.hotCue (0);
        std::vector<float> l (block), r (block);
        q.render (l.data(), r.data(), block);
        const double advance = (double) block / sr / beatSec;
        const double after = exactBeat();
        double err = frac (after) - frac (before + advance);
        if (err > 0.5) err -= 1.0;
        if (err < -0.5) err += 1.0;
        rep.check (std::abs (err) < sampleBeats && std::floor (after) == 40.0, "Hot cue con quantize mantiene la fase (error < 1 muestra)",
                   juce::String (err * beatSec * 1.0e6, 2) + " µs, beat "_u + juce::String (after, 4));

        // Clicking the waveform at beat 70.9 while playing (quantize on) lands in beat 70 with the same phase.
        {
            const double sb = exactBeat();
            q.seekInTime (g.timeOfBeat (70.9));
            q.render (l.data(), r.data(), block);
            const double sa = exactBeat();
            double sErr = frac (sa) - frac (sb + advance);
            if (sErr > 0.5) sErr -= 1.0;
            if (sErr < -0.5) sErr += 1.0;
            rep.check (std::abs (sErr) < sampleBeats && std::floor (sa) == 70.0, "Tocar la onda con quantize mantiene la fase",
                       juce::String (sErr * beatSec * 1.0e6, 2) + " µs, beat "_u + juce::String (sa, 4));
        }

        // Beat jump +4 is exactly 4 beats.
        const double bj0 = exactBeat();
        q.beatJump (4.0);
        q.render (l.data(), r.data(), block);
        const double bjErr = exactBeat() - (bj0 + 4.0 + advance);
        rep.check (std::abs (bjErr) < sampleBeats, "Beat jump exacto (+4 beats)", juce::String (bjErr * beatSec * 1.0e6, 2) + " µs"_u);

        // Auto loop pressed 3 ms after beat 60 starts exactly on beat 60 (never the previous beat).
        q.seek (g.timeOfBeat (60) + 0.003 - (double) block / sr);
        q.render (l.data(), r.data(), block);
        q.setAutoLoop (4.0);
        q.render (l.data(), r.data(), block);
        rep.check (std::abs (g.beatAt (q.getLoopStart()) - 60.0) < 1e-9 && std::abs (q.getLoopBeats() - 4.0) < 1e-9,
                   "Auto loop arranca exacto en el beat (aunque se apriete 3 ms tarde)",
                   "inicio beat " + juce::String (g.beatAt (q.getLoopStart()), 6));
        q.exitLoop();

        // Resolution 1/4: a cue set at beat 30.30 snaps to 30.25.
        q.setPlaying (false);
        q.setQuantizeBeats (0.25);
        q.seek (g.timeOfBeat (30.30));
        run (q, 0.01);
        q.clearHotCue (1);
        q.hotCue (1);
        rep.check (std::abs (g.beatAt (q.getHotCue (1)) - 30.25) < 1e-9, "Resolución 1/4 de beat"_u, juce::String (g.beatAt (q.getHotCue (1)), 4));

        // With key lock the jump also keeps the phase (stretcher latency compensated).
        q.setQuantizeBeats (1.0);
        q.setKeyLock (true);
        q.setPitch (0.05);
        q.seek (g.timeOfBeat (20.61));
        q.setPlaying (true);
        run (q, 0.5);
        const double kb = exactBeat();
        q.hotCue (0);
        q.render (l.data(), r.data(), block);
        double kErr = frac (exactBeat()) - frac (kb + advance * 1.05);
        if (kErr > 0.5) kErr -= 1.0;
        if (kErr < -0.5) kErr += 1.0;
        rep.check (std::abs (kErr * beatSec) < 0.001, "Hot cue con key lock mantiene la fase (< 1 ms)", juce::String (kErr * beatSec * 1000.0, 3) + " ms");
    }

    std::cout << "== Carga y play inmediato" << std::endl;
    {
        // Deck playing another track with key lock, then a new track is loaded and played at once.
        Deck dk (0);
        dk.prepare (sr);
        dk.setTrack (tb);
        dk.setKeyLock (true);
        dk.setPitch (0.05);
        dk.setPlaying (true);
        run (dk, 1.0);
        dk.setPlaying (false);
        run (dk, 0.02);
        auto tone = sineTrack (1000.0, 48000.0, 5.0, 0.5f);
        dk.setTrack (tone);
        dk.setKeyLock (false);
        dk.setPitch (0.0);
        dk.setPlaying (true);
        const auto y = capture (dk, 0.5);
        const double db = sineResidualDb (y, 1000.0, sr, 600);   // from 12.5 ms on (after the 4 ms fade-in)
        rep.check (db < -80.0, "Cargar y dar play al instante suena limpio (sin restos del tema anterior)", juce::String (db, 1) + " dB");
    }

    std::cout << "== BEAT FX" << std::endl;
    {
        // Run one Beat FX on a stereo signal with a 120 BPM grid (1 beat = 0.5 s at 48 kHz).
        using BT = BeatFx::Type;
        const double bpsGrid = 2.0 / sr;
        // Music-like test signal: two tones plus deterministic noise (a pure tone would make echoes add up in phase).
        auto signal = [] (juce::int64 k)
        {
            auto h = (juce::uint32) (k * 2654435761u); h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
            const float nz = (float) (h & 0xffff) / 32768.0f - 1.0f;
            return (float) (0.2 * std::sin (0.00523 * (double) k) + 0.1 * std::sin (0.0731 * (double) k)) + 0.15f * nz;
        };
        struct Run { std::vector<float> in, out; };
        // The control value that shows a given BEAT ("1/2", "1/4"…), whatever the effect's default.
        auto beatParam = [] (BT t, const char* label)
        {
            for (int i = 0; i < 256; ++i)
                if (const float p = ((float) i + 0.5f) / 256.0f; BeatFx::paramText (t, p) == label) return p;
            return 0.5f;
        };
        auto runFx = [&] (BT t, float level, float paramValue, double seconds, double onAt, double offAt, double startBeat)
        {
            BeatFx fx;
            fx.prepare (sr, block);
            fx.type = (int) t; fx.wet = level; fx.param = paramValue;
            Run res;
            const int total = (int) (seconds * sr / block);
            std::vector<float> l (block), r (block);
            for (int b = 0; b < total; ++b)
            {
                const double tSec = (double) b * block / sr;
                fx.enabled = tSec >= onAt && tSec < offAt;
                for (int i = 0; i < block; ++i)
                {
                    const auto k = (juce::int64) b * block + i;
                    l[(size_t) i] = r[(size_t) i] = signal (k);
                    res.in.push_back (l[(size_t) i]);
                }
                fx.process (l.data(), r.data(), block, 120.0, startBeat + (double) b * block * bpsGrid, bpsGrid);
                res.out.insert (res.out.end(), l.begin(), l.end());
            }
            return res;
        };

        // 1. All 14 are stable, on and off, at every LEVEL/DEPTH extreme.
        juce::String unstable;
        for (int t = 0; t < (int) BT::numTypes; ++t)
            for (float lv : { 0.0f, 1.0f })
            {
                const auto res = runFx ((BT) t, lv, BeatFx::defaultParam ((BT) t), 3.0, 0.3, 2.0, 0.0);
                float pk = 0.0f; bool finite = true;
                for (auto v : res.out) { finite = finite && std::isfinite (v); pk = juce::jmax (pk, std::abs (v)); }
                if (! finite || pk > 1.6f) unstable << BeatFx::typeName ((BT) t) << " ";
            }
        rep.check (unstable.isEmpty(), "Los BEAT FX procesan estable (sin NaN ni desbordes)", unstable);

        // 1b. ECHO, PING PONG and LOW CUT ECHO at the top of LEVEL/DEPTH (almost endless repeats) over music in
        //     time with the echo (it repeats every beat, so every repeat adds up): the repeats keep one level.
        {
            juce::String piling;
            const juce::int64 beat = (juce::int64) (sr / 2.0);
            for (auto t : { BT::echo, BT::pingPong, BT::lowCutEcho })
            {
                BeatFx fx; fx.prepare (sr, block);
                fx.type = (int) t; fx.wet = 1.0f; fx.param = BeatFx::defaultParam (t); fx.enabled = true;
                std::vector<float> l (block), r (block);
                float early = 0.0f, late = 0.0f;
                const int total = (int) (20.0 * sr / block);
                for (int b = 0; b < total; ++b)
                {
                    for (int i = 0; i < block; ++i)
                        l[(size_t) i] = r[(size_t) i] = 2.5f * signal (((juce::int64) b * block + i) % beat);
                    std::vector<float> in (l);
                    fx.process (l.data(), r.data(), block, 120.0, (double) b * block * bpsGrid, bpsGrid);
                    const double tSec = (double) b * block / sr;
                    for (int i = 0; i < block; ++i)
                    {
                        const float wet = std::abs (l[(size_t) i] - in[(size_t) i]);
                        if (tSec > 3.0 && tSec < 6.0) early = juce::jmax (early, wet);
                        if (tSec > 16.0) late = juce::jmax (late, wet);
                    }
                }
                if (late > 1.0f || late > early * 1.5f)
                    piling << BeatFx::typeName (t) << " (" << juce::String (early, 2) << " → " << juce::String (late, 2) << ") ";
            }
            rep.check (piling.isEmpty(), "El eco al máximo no se acumula ni satura con música a tiempo", piling);
        }

        // 2. DELAY / ECHO / PING PONG / SPIRAL / REVERB: the track keeps its level, the effect is
        //    clearly heard, and it keeps ringing after FX is switched off (input silent), then dies out.
        juce::String weak, endless;
        for (auto t : { BT::delay, BT::echo, BT::pingPong, BT::spiral, BT::reverb })
        {
            BeatFx fx;
            fx.prepare (sr, block);
            fx.type = (int) t; fx.wet = 0.8f; fx.param = BeatFx::defaultParam (t); fx.enabled = true;
            std::vector<float> l (block), r (block);
            double inE = 0, outE = 0, diffE = 0, ringE = 0, endE = 0;
            const int total = (int) (14.0 * sr / block);
            for (int b = 0; b < total; ++b)
            {
                const double tSec = (double) b * block / sr;
                if (tSec >= 3.0) fx.enabled = false;
                for (int i = 0; i < block; ++i)
                    l[(size_t) i] = r[(size_t) i] = tSec < 3.0 ? signal ((juce::int64) b * block + i) : 0.0f;
                std::vector<float> dry (l);
                fx.process (l.data(), r.data(), block, 120.0, (double) b * block * bpsGrid, bpsGrid);
                for (int i = 0; i < block; ++i)
                {
                    if (tSec > 1.0 && tSec < 3.0) { inE += dry[(size_t) i] * dry[(size_t) i]; outE += l[(size_t) i] * l[(size_t) i];
                                                    diffE += (l[(size_t) i] - dry[(size_t) i]) * (l[(size_t) i] - dry[(size_t) i]); }
                    if (tSec >= 3.0 && tSec < 3.3) ringE += l[(size_t) i] * l[(size_t) i];
                    if (tSec > 13.5) endE += l[(size_t) i] * l[(size_t) i];
                }
            }
            const double effDb = 10.0 * std::log10 (diffE / juce::jmax (1e-12, inE));
            const double gainDb = 10.0 * std::log10 (outE / juce::jmax (1e-12, inE));
            if (effDb < -12.0 || gainDb < -1.0 || gainDb > 6.0 || ringE < 1.0)
                weak << BeatFx::typeName (t) << " (efecto " << juce::String (effDb, 1) << " dB, nivel " << juce::String (gainDb, 1) << " dB) ";
            if (endE > 1.0e-3) endless << BeatFx::typeName (t) << " ";
        }
        rep.check (weak.isEmpty(), "DELAY/ECHO/PING PONG/SPIRAL/REVERB: se escuchan, no bajan el tema y siguen sonando al apagar"_u, weak);
        rep.check (endless.isEmpty(), "BEAT FX: las colas se apagan solas", endless);

        // 3. DELAY = one repeat, ECHO = several: an impulse in, count the repeats.
        auto repeats = [&] (BT t)
        {
            BeatFx fx; fx.prepare (sr, block);
            fx.type = (int) t; fx.wet = 1.0f; fx.param = beatParam (t, "1/2"); fx.enabled = true;   // 1/2 beat = 12000
            std::vector<float> l (block), r (block), out;
            for (int b = 0; b < (int) (4.0 * sr / block); ++b)
            {
                std::fill (l.begin(), l.end(), 0.0f); std::fill (r.begin(), r.end(), 0.0f);
                if (b == 10) l[0] = r[0] = 1.0f;
                fx.process (l.data(), r.data(), block, 120.0, (double) b * block * bpsGrid, bpsGrid);
                out.insert (out.end(), l.begin(), l.end());
            }
            int count = 0;
            for (int k = 1; k < 7; ++k)
            {
                const size_t at = (size_t) (10 * block + k * 12000);
                float pk = 0.0f;
                for (size_t i = at - 8; i < at + 8 && i < out.size(); ++i) pk = juce::jmax (pk, std::abs (out[i]));
                if (pk > 0.02f) ++count;
            }
            return count;
        };
        const int dRep = repeats (BT::delay), eRep = repeats (BT::echo);
        rep.check (dRep == 1 && eRep >= 4, "DELAY repite una vez y ECHO repite varias veces apagándose, a 1/2 beat exacto",
                   "DELAY " + juce::String (dRep) + " · ECHO " + juce::String (eRep));

        // 4. TRANS cuts on the grid: 1/4-beat cells, sound in the first part, cut in the last part.
        {
            const auto res = runFx (BT::trans, 1.0f, beatParam (BT::trans, "1/4"), 2.0, 0.2, 9.0, 0.0);
            const int cell = 6000;                                           // 1/4 beat
            double openE = 0, cutE = 0;
            for (int c = 4; c < 15; ++c)                                    // 0.5 s … 1.9 s
                for (int i = 0; i < cell; ++i)
                {
                    const size_t k = (size_t) (c * cell + i);
                    const double v = (double) res.out[k] * res.out[k];
                    if (i > 300 && i < cell / 2 - 300) openE += v;
                    if (i > cell * 2 / 3 + 300 && i < cell - 300) cutE += v;
                }
            rep.check (cutE < openE * 1.0e-3, "TRANS corta en la grilla (1/4 beat), siempre en tiempo",
                       juce::String (10.0 * std::log10 (juce::jmax (1e-12, cutE) / juce::jmax (1e-12, openE)), 0) + " dB en el corte");
        }

        // 5. ROLL: pressed mid-beat, it repeats the 1/4 beat that started on the grid — sample exact.
        {
            const double onAt = 1.0 + 0.0021;                                     // not on a grid line
            const auto res = runFx (BT::roll, 1.0f, beatParam (BT::roll, "1/4"), 2.0, onAt, 9.0, 0.0);
            const int onSample = (int) std::ceil (onAt * sr / block) * block;
            const int L = 6000;
            const int startCell = (onSample / L) * L;                             // last 1/4 beat boundary
            double err = 0.0;
            for (int k = onSample + 1000; k < onSample + 3 * L; ++k)
            {
                const int rel = (k - startCell) % L;
                if (rel < 200) continue;                                          // wrap crossfade
                err = juce::jmax (err, (double) std::abs (res.out[(size_t) k] - signal (startCell + rel)));
            }
            rep.check (err < 1.0e-3, "ROLL repite el 1/4 beat desde la línea de la grilla (exacto a la muestra)", juce::String (err, 5));
        }

        // 6. VINYL BRAKE slows the sound to a stop over the BEAT time (1 beat), and comes back when off.
        {
            const auto res = runFx (BT::vinylBrake, 1.0f, BeatFx::defaultParam (BT::vinylBrake), 3.0, 0.5, 2.0, 0.0);
            auto rmsAt = [&] (double a, double b2) { double e = 0; int c = 0; for (size_t k = (size_t) (a * sr); k < (size_t) (b2 * sr); ++k) { e += res.out[k] * res.out[k]; ++c; } return std::sqrt (e / c); };
            const double before = rmsAt (0.2, 0.45), stopped = rmsAt (1.2, 1.9), after = rmsAt (2.1, 2.5);
            rep.check (stopped < before * 0.02 && after > before * 0.9, "VINYL BRAKE frena hasta parar en 1 beat y vuelve al apagar",
                       juce::String (stopped / before * 100.0, 1) + " % → "_u + juce::String (after / before * 100.0, 0) + " %");
        }
    }

    std::cout << "== Auto-gain sin aplastar" << std::endl;
    {
        // A quiet track already mastered to 0 dBFS is not lifted into the limiter; one with room is.
        AudioEngine ae;
        ae.autoGainTargetLufs = -9.0f;
        LoadedTrack full;  full.loudnessLufs = -12.0; full.samplePeakDb = 0.0;  full.truePeakDb = 0.8;
        LoadedTrack room;  room.loudnessLufs = -16.0; room.samplePeakDb = -6.0; room.truePeakDb = -5.8;
        LoadedTrack loud;  loud.loudnessLufs = -6.5;  loud.samplePeakDb = 0.0;  loud.truePeakDb = 2.2;
        const float a = ae.autoGainTrimFor (full), b = ae.autoGainTrimFor (room), c = ae.autoGainTrimFor (loud);
        rep.check (std::abs (a + 0.5f) < 0.01f && std::abs (b - 5.5f) < 0.01f && std::abs (c + 2.5f) < 0.01f,
                   "Auto-gain: sube un tema solo hasta donde le alcanza el margen, baja los fuertes al nivel",
                   juce::String (a, 1) + " / " + juce::String (b, 1) + " / " + juce::String (c, 1) + " dB");
    }

    std::cout << "== EQ centrado transparente" << std::endl;
    {
        // A loud, clipped master through the channel with the EQ centred (a physical knob slightly off
        // centre too) must come out exactly as it went in: the band split would raise its peaks.
        ChannelStrip ch;
        ch.prepare (sr, block);
        ch.eqLow = 0.497f; ch.eqMid = 0.5f; ch.eqHigh = 0.503f;
        std::vector<float> l (block), r (block), l0 (block), r0 (block);
        double maxDiff = 0.0;
        juce::Random rnd (7);
        for (int k = 0; k < 200; ++k)
        {
            for (int i = 0; i < block; ++i)
            {
                const double tt = (double) (k * block + i) / sr;
                const float x = juce::jlimit (-1.0f, 1.0f, (float) (2.5 * std::sin (2.0 * juce::MathConstants<double>::pi * 55.0 * tt)
                                                                 + 0.6 * std::sin (2.0 * juce::MathConstants<double>::pi * 3100.0 * tt)) + 0.1f * rnd.nextFloat());
                l[(size_t) i] = r[(size_t) i] = l0[(size_t) i] = r0[(size_t) i] = x;
            }
            ch.processPreFader (l.data(), r.data(), block, 120.0);
            for (int i = 0; i < block; ++i) maxDiff = juce::jmax (maxDiff, (double) std::abs (l[(size_t) i] - l0[(size_t) i]));
        }
        rep.check (maxDiff < 1.0e-6, "EQ al centro: el sonido pasa intacto (sin subir picos)", juce::String (maxDiff, 8));
    }

    std::cout << "== Filtro de color al extremo" << std::endl;
    {
        // FILTER all the way down (LPF) or up (HPF): the channel is almost silent, as on a Pioneer mixer.
        auto level = [&] (float knob)
        {
            ChannelStrip ch;
            ch.prepare (sr, block);
            ch.colorType = (int) ChannelStrip::Color::filter;
            ch.colorOn = true;
            ch.filter = knob;
            std::vector<float> l (block), r (block);
            double in = 0.0, out = 0.0;
            for (int k = 0; k < 300; ++k)
            {
                for (int i = 0; i < block; ++i)
                {
                    const double tt = (double) (k * block + i) / sr;
                    const auto w = [tt] (double f) { return std::sin (2.0 * juce::MathConstants<double>::pi * f * tt); };
                    const float x = (float) (0.4 * w (55.0) + 0.3 * w (440.0) + 0.2 * w (3100.0) + 0.1 * w (9000.0));
                    l[(size_t) i] = r[(size_t) i] = x;
                    if (k >= 100) in += (double) x * x;
                }
                ch.processPreFader (l.data(), r.data(), block, 120.0);
                if (k >= 100) for (int i = 0; i < block; ++i) out += (double) l[(size_t) i] * l[(size_t) i];
            }
            return 10.0 * std::log10 (out / in + 1.0e-12);
        };
        const double lo = level (-1.0f), hi = level (1.0f), mid = level (0.0f);
        rep.check (lo < -24.0 && hi < -24.0 && std::abs (mid) < 0.1,
                   "Filtro de color al extremo (LPF abajo, HPF arriba): el canal queda casi mudo"_u,
                   "LPF " + juce::String (lo, 1) + " dB · HPF " + juce::String (hi, 1) + " dB · centro " + juce::String (mid, 2) + " dB");
    }

    std::cout << "== Margen al mezclar" << std::endl;
    {
        // Two decks at full fader: the master sits at the power of one (−3 dB); one deck alone is untouched.
        auto toneA = sineTrack (200.0, 48000.0, 10.0, 0.4f); toneA->setGrid ({ 120.0, 0.0 });
        auto toneB = sineTrack (300.0, 48000.0, 10.0, 0.4f); toneB->setGrid ({ 120.0, 0.0 });
        auto rms = [&] (bool headroom, bool both)
        {
            AudioEngine ae;
            ae.prepareForTest (sr, block, 2);
            ae.autoGain = false;
            ae.limiter().enabled = false;
            ae.mixHeadroom = headroom;
            ae.deck (0).setTrack (toneA); ae.deck (1).setTrack (toneB);
            ae.deck (0).setPlaying (true);
            ae.deck (1).setPlaying (both);
            std::array<std::vector<float>, 2> o; for (auto& v : o) v.assign (block, 0.0f);
            float* outs[2] = { o[0].data(), o[1].data() };
            double e = 0.0; int n = 0;
            for (int b = 0; b < 200; ++b)
            {
                ae.audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, block, {});
                if (b > 150) for (auto v : o[0]) { e += (double) v * v; ++n; }
            }
            return std::sqrt (e / n);
        };
        const double twoOff = rms (false, true), twoOn = rms (true, true), oneOff = rms (false, false), oneOn = rms (true, false);
        const double dbTwo = juce::Decibels::gainToDecibels (twoOn / twoOff), dbOne = juce::Decibels::gainToDecibels (oneOn / oneOff);
        rep.check (std::abs (dbTwo + 3.01) < 0.2 && std::abs (dbOne) < 0.01,
                   "Margen al mezclar: dos decks a fondo bajan 3 dB, uno solo no cambia",
                   juce::String (dbTwo, 2) + " dB / " + juce::String (dbOne, 3) + " dB");
    }

    std::cout << "== Salidas de audio" << std::endl;
    {
        // A 4-output card: SOLO ALTAVOCES, ALTAVOCES + AUDIFONOS, DIVISOR EN "Y" and DECKS SEPARADOS.
        auto toneA = sineTrack (200.0, 48000.0, 10.0, 0.4f); toneA->setGrid ({ 120.0, 0.0 });
        auto toneB = sineTrack (300.0, 48000.0, 10.0, 0.4f); toneB->setGrid ({ 120.0, 0.0 });
        auto measure = [&] (int mode, bool split)
        {
            AudioEngine ae;
            ae.prepareForTest (sr, block, 4);
            ae.autoGain = false;
            ae.limiter().enabled = false;
            ae.deck (0).setTrack (toneA); ae.deck (1).setTrack (toneB);
            ae.deck (0).setPlaying (true);
            ae.deck (1).setPlaying (true);
            ae.channel (0).pfl = true;                       // headphones listen to deck 1 only
            ae.cueMix = 0.0f;
            ae.crossfader = -1.0f;                           // master = deck 1 only
            ae.outputMode = mode; ae.splitMono = split;
            ae.masterChannel = 0; ae.phonesChannel = 2; ae.deckChannel[0] = 0; ae.deckChannel[1] = 2;
            std::array<std::vector<float>, 4> o; for (auto& v : o) v.assign (block, 0.0f);
            float* outs4[4] = { o[0].data(), o[1].data(), o[2].data(), o[3].data() };
            std::array<double, 4> e {};
            for (int b = 0; b < 60; ++b)
            {
                ae.audioDeviceIOCallbackWithContext (nullptr, 0, outs4, 4, block, {});
                if (b > 20) for (int c = 0; c < 4; ++c) for (auto v : o[(size_t) c]) e[(size_t) c] += (double) v * v;
            }
            for (auto& x : e) x = std::sqrt (x / (39.0 * block));
            return e;
        };
        const auto spk = measure (AudioEngine::speakersOnly, false);
        const auto both = measure (AudioEngine::speakersPhones, false);
        const auto ysplit = measure (AudioEngine::speakersPhones, true);
        const auto sep = measure (AudioEngine::separateDecks, false);
        const bool okSpk  = spk[0] > 0.1 && spk[1] > 0.1 && spk[2] < 1e-6 && spk[3] < 1e-6;
        const bool okBoth = both[0] > 0.1 && both[2] > 0.1 && both[3] > 0.1;
        const bool okY    = ysplit[0] > 0.1 && ysplit[1] > 0.1 && ysplit[2] < 1e-6 && ysplit[3] < 1e-6;
        const bool okSep  = sep[0] > 0.1 && sep[1] > 0.1 && sep[2] > 0.1 && sep[3] > 0.1;
        rep.check (okSpk && okBoth && okY && okSep, "Salidas: solo altavoces, altavoces + auriculares, divisor en Y y decks separados"_u,
                   juce::String (okSpk ? "ok" : "ALTAVOCES") + " · " + (okBoth ? "ok" : "AURIC.") + " · " + (okY ? "ok" : "Y") + " · " + (okSep ? "ok" : "DECKS"));
    }

    std::cout << "== FX post-fader" << std::endl;
    {
        // As on a club mixer: with ECHO / REVERB on, pulling the channel fader down stops feeding the effect,
        // but its tail keeps ringing at full level; without effects the fader still silences the deck.
        auto tone = sineTrack (220.0, 48000.0, 30.0, 0.5f);
        tone->setGrid ({ 120.0, 0.0 });
        juce::String bad;
        for (int type : { (int) BeatFx::Type::echo, (int) BeatFx::Type::reverb, -1 })
        {
            AudioEngine pe;
            pe.prepareForTest (sr, block);
            pe.autoGain = false;
            pe.limiter().enabled = false;
            auto& dk = pe.deck (0);
            dk.setTrack (tone);
            dk.setPlaying (true);
            auto& bx = pe.beatFx();                                   // BEAT FX section on CH 1
            if (type >= 0) { bx.select ((BeatFx::Type) type); bx.level = 0.7f; bx.param = 0.5f; bx.target = 0; bx.on = true; }
            std::vector<float> ol (block), orr (block);
            float* o2[2] = { ol.data(), orr.data() };
            auto rms = [&] (int count)
            {
                double a = 0;
                for (int k = 0; k < count; ++k)
                {
                    pe.audioDeviceIOCallbackWithContext (nullptr, 0, o2, 2, block, {});
                    for (auto v : ol) a += (double) v * v;
                }
                return std::sqrt (a / (count * block));
            };
            const double before = rms (150);
            pe.channel (0).fader = 0.0f;
            rms (2);
            const double tail = rms ((int) (0.25 * sr / block));     // the ½ s right after the fader closes
            const double ratio = tail / juce::jmax (1.0e-9, before);
            const bool ok = type < 0 ? ratio < 1.0e-3 : ratio > 0.15;
            if (! ok) bad << (type < 0 ? juce::String ("sin FX") : BeatFx::typeName ((BeatFx::Type) type)) << " (" << juce::String (ratio * 100.0, 1) << " %) ";
        }
        rep.check (bad.isEmpty(), "Bajar el fader deja sonar la cola del ECHO / REVERB (FX post-fader)"_u, bad);
    }

    std::cout << "== BEAT FX del mixer de club: los 14 efectos" << std::endl;
    {
        // Every effect of the club mixer's selector runs on music, stays finite, changes the sound,
        // and offers the BEAT values of the owner's manual.
        juce::String bad;
        for (auto t : BeatFx::clubOrder())
        {
            BeatFx fx; fx.prepare (sr, block);
            fx.type = (int) t; fx.param = BeatFx::defaultParam (t); fx.wet = juce::jmax (0.6f, BeatFx::defaultLevel (t)); fx.enabled = true;
            std::vector<float> l (block), r (block);
            double diff = 0, energy = 0; bool finite = true; juce::int64 k = 0;
            for (int b = 0; b < (int) (3.0 * sr / block); ++b)
            {
                std::vector<float> dry (block);
                for (int i = 0; i < block; ++i, ++k)
                {
                    const double tsec = (double) k / sr;
                    const float kick = (float) (0.6 * std::exp (-std::fmod (tsec, 0.5) * 18.0) * std::sin (6.283 * 60.0 * tsec));
                    dry[(size_t) i] = l[(size_t) i] = r[(size_t) i] = kick + 0.15f * (float) std::sin (6.283 * 330.0 * tsec + 0.3 * std::sin (2.0 * tsec));
                }
                fx.process (l.data(), r.data(), block, 120.0, (double) (k - block) * 2.0 / sr, 2.0 / sr);
                for (int i = 0; i < block; ++i)
                {
                    finite = finite && std::isfinite (l[(size_t) i]) && std::abs (l[(size_t) i]) < 8.0f;
                    if (b > 20) { diff += std::pow (l[(size_t) i] - dry[(size_t) i], 2.0); energy += std::pow (dry[(size_t) i], 2.0); }
                }
            }
            const double rel = std::sqrt (diff / juce::jmax (1.0e-12, energy));
            if (! finite || rel < 0.03) bad << BeatFx::typeName (t) << " (" << juce::String (rel, 3) << ") ";
        }
        const bool beats = BeatFx::paramText (BeatFx::Type::echo, BeatFx::defaultParam (BeatFx::Type::echo)) == "1"
                        && BeatFx::paramText (BeatFx::Type::tripletFilter, BeatFx::defaultParam (BeatFx::Type::tripletFilter)) == "4/3"
                        && BeatFx::paramText (BeatFx::Type::tripletRoll, BeatFx::defaultParam (BeatFx::Type::tripletRoll)) == "1/3"
                        && BeatFx::paramText (BeatFx::Type::reverb, BeatFx::defaultParam (BeatFx::Type::reverb)) == "90%"
                        && BeatFx::paramText (BeatFx::Type::mobius, BeatFx::stepBeat (BeatFx::Type::mobius, 1.0f, 0)) == "-1/16"
                        && BeatFx::paramText (BeatFx::Type::delay, BeatFx::stepBeat (BeatFx::Type::delay, 0.0f, 3)) == "1/3";
        rep.check (bad.isEmpty() && beats && BeatFx::clubOrder().size() == 11,
                   "Los BEAT FX que ofrece OpenMix suenan, son estables y tienen los BEAT del manual"_u,
                   bad.isEmpty() ? (beats ? juce::String ("ok") : juce::String ("valores de BEAT distintos")) : bad);
    }

    std::cout << "== BEAT FX: TIME" << std::endl;
    {
        // TIME = 250 ms puts DELAY's repeat at 250 ms, whatever BEAT says (here 1 beat = 500 ms at 120 BPM).
        auto firstRepeatMs = [&] (float timeMs)
        {
            BeatFx fx; fx.prepare (sr, block);
            fx.type = (int) BeatFx::Type::delay; fx.param = BeatFx::defaultParam (BeatFx::Type::delay); fx.wet = 1.0f;
            fx.timeMs = timeMs; fx.enabled = true;
            std::vector<float> l (block), r (block), all;
            for (int b = 0; b < (int) (1.5 * sr / block); ++b)
            {
                std::fill (l.begin(), l.end(), 0.0f); std::fill (r.begin(), r.end(), 0.0f);
                if (b == 4) l[0] = r[0] = 1.0f;
                fx.process (l.data(), r.data(), block, 120.0, b * block * 2.0 / sr, 2.0 / sr);
                all.insert (all.end(), l.begin(), l.end());
            }
            size_t best = 0;
            for (size_t i = (size_t) (4 * block + 64); i < all.size(); ++i) if (std::abs (all[i]) > std::abs (all[best])) best = i;
            return ((double) best - 4.0 * block) * 1000.0 / sr;
        };
        const double beat = firstRepeatMs (0.0f), timed = firstRepeatMs (250.0f);
        rep.check (std::abs (beat - 500.0) < 3.0 && std::abs (timed - 250.0) < 3.0, "BEAT FX: la perilla TIME fija el tiempo en ms (y sin ella sigue el BEAT)"_u,
                   "BEAT " + juce::String (beat, 1) + " ms · TIME " + juce::String (timed, 1) + " ms");
    }

    std::cout << "== SOUND COLOR FX: SWEEP" << std::endl;
    {
        // Right: band-pass that narrows (the centre passes, far tones drop). Left: band-stop (the centre drops).
        auto level = [&] (double hz, float knob)
        {
            ChannelStrip ch; ch.prepare (sr, block);
            ch.colorType = (int) ChannelStrip::Color::sweep; ch.colorOn = true; ch.colorParam = 0.5f; ch.filter = knob;
            std::vector<float> l (block), r (block);
            double e = 0; juce::int64 k = 0;
            for (int b = 0; b < (int) (1.0 * sr / block); ++b)
            {
                for (int i = 0; i < block; ++i, ++k) l[(size_t) i] = r[(size_t) i] = 0.3f * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) k / sr);
                ch.processPreFader (l.data(), r.data(), block, 120.0);
                if (b > 20) for (auto v : l) e += (double) v * v;
            }
            return std::sqrt (e);
        };
        const double centre = 150.0 * std::pow (2.0, 0.5 * 6.5);
        const double off = level (centre, 0.0f);
        const double passC = level (centre, 0.9f) / off, passFar = level (centre / 8.0, 0.9f) / level (centre / 8.0, 0.0f);
        const double stopC = level (centre, -0.9f) / off;
        rep.check (passC > 0.7 && passFar < 0.2 && stopC < 0.2,
                   "SOUND COLOR FX SWEEP: a la derecha pasa-banda, a la izquierda corta-banda (PARAMETER = centro)"_u,
                   "centro " + juce::String (passC, 2) + " · lejos " + juce::String (passFar, 2) + " · corta-banda " + juce::String (stopC, 2));
    }

    std::cout << "== Mixer de club: BEAT FX y SOUND COLOR FX" << std::endl;
    {
        // One BEAT FX for the whole mixer, placed by CH SELECT; FX FREQUENCY keeps the other bands dry;
        // the COLOR knobs do nothing until a SOUND COLOR FX button is lit.
        auto tone = sineTrack (220.0, 48000.0, 30.0, 0.5f);
        tone->setGrid ({ 120.0, 0.0 });
        auto hiTone = sineTrack (6000.0, 48000.0, 30.0, 0.5f);
        hiTone->setGrid ({ 120.0, 0.0 });
        auto run = [&] (const std::function<void (AudioEngine&)>& setup, const std::shared_ptr<LoadedTrack>& t0,
                        const std::shared_ptr<LoadedTrack>& t1, bool play1, double& dev0, double* levelRatio = nullptr)
        {
            // Returns how much the output differs from the same mix without the change (relative RMS).
            auto render = [&] (bool apply)
            {
                AudioEngine pe;
                pe.prepareForTest (sr, block);
                pe.autoGain = false;
                pe.limiter().enabled = false;
                pe.deck (0).setTrack (t0);
                pe.deck (0).setPlaying (true);
                if (t1 != nullptr) { pe.deck (1).setTrack (t1); pe.deck (1).setPlaying (play1); }
                if (apply) setup (pe);
                std::vector<float> ol (block), orr (block), all;
                float* o2[2] = { ol.data(), orr.data() };
                for (int k = 0; k < (int) (1.5 * sr / block); ++k)
                {
                    pe.audioDeviceIOCallbackWithContext (nullptr, 0, o2, 2, block, {});
                    all.insert (all.end(), ol.begin(), ol.end());
                }
                return all;
            };
            const auto a = render (false), b = render (true);
            double d = 0, e = 0, eb = 0;
            for (size_t i = a.size() / 3; i < a.size(); ++i) { d += (a[i] - b[i]) * (a[i] - b[i]); e += a[i] * a[i]; eb += b[i] * b[i]; }
            dev0 = std::sqrt (d / juce::jmax (1.0e-12, e));
            if (levelRatio != nullptr) *levelRatio = std::sqrt (eb / juce::jmax (1.0e-12, e));
        };
        double master = 0, xfOther = 0, lowOnly = 0, lowLevel = 0, colorOff = 0, colorOn = 0;
        run ([] (AudioEngine& e) { auto& b = e.beatFx(); b.select (BeatFx::Type::echo); b.level = 1.0f; b.target = AudioEngine::BeatFxSection::master; b.on = true; },
             tone, nullptr, false, master);
        // XF-B with CH 1 on side A (CH 2 silent): nothing may change.
        run ([] (AudioEngine& e) { e.channel (0).xfAssign = (int) ChannelStrip::XfAssign::a; auto& b = e.beatFx(); b.select (BeatFx::Type::filter);
                                   b.level = 1.0f; b.target = AudioEngine::BeatFxSection::xfB; b.on = true; },
             tone, nullptr, false, xfOther);
        // FX FREQUENCY = LOW only: a 6 kHz tone goes through untouched.
        run ([] (AudioEngine& e) { auto& b = e.beatFx(); b.select (BeatFx::Type::filter); b.level = 1.0f; b.target = 0;
                                   b.bands[1] = false; b.bands[2] = false; b.on = true; },
             hiTone, nullptr, false, lowOnly, &lowLevel);
        run ([] (AudioEngine& e) { for (int d = 0; d < 2; ++d) e.channel (d).colorOn = false; e.channel (0).filter = -0.8f; },
             tone, nullptr, false, colorOff);
        run ([] (AudioEngine& e) { e.channel (0).colorType = (int) ChannelStrip::Color::filter; e.channel (0).colorOn = true; e.channel (0).filter = -0.95f; },
             hiTone, nullptr, false, colorOn);
        rep.check (master > 0.2 && xfOther < 0.02 && std::abs (lowLevel - 1.0) < 0.05 && colorOff < 0.01 && colorOn > 0.5,
                   "Mixer de club: BEAT FX en MASTER / XF-A / XF-B, FX FREQUENCY por bandas y COLOR solo con un botón encendido"_u,
                   "master " + juce::String (master, 2) + " · XF otro lado " + juce::String (xfOther, 3) + " · solo LOW: nivel de los agudos "
                   + juce::String (lowLevel, 3) + " · COLOR apagado " + juce::String (colorOff, 3) + " · COLOR encendido " + juce::String (colorOn, 2));
    }

    std::cout << "== Funciones de deck" << std::endl;
    {
        Deck c (0);
        c.prepare (sr);
        auto quiet = std::make_shared<LoadedTrack>();     // 1.5 s silence, then the groove
        quiet->sampleRate = ta->sampleRate;
        const int lead = (int) (1.5 * ta->sampleRate);
        quiet->audio.setSize (2, ta->numSamples() + lead);
        quiet->audio.clear();
        for (int ch = 0; ch < 2; ++ch) quiet->audio.copyFrom (ch, lead, ta->audio, ch, 0, ta->numSamples());
        quiet->wave = Analysis::computeWaveform (quiet->audio, quiet->sampleRate);
        quiet->setGrid ({ ta->grid().bpm, ta->grid().firstBeatSeconds + 1.5 });
        c.setTrack (quiet);
        rep.check (std::abs (c.getCuePoint() - 1.5) < 0.02, "Auto cue en el primer sonido", juce::String (c.getCuePoint(), 3) + " s");

        // Hot cue while paused: jumps there and keeps playing after the pad is released.
        c.seek (10.0);
        run (c, 0.01);
        c.hotCue (2);                       // set at 10 s
        c.seek (3.0);
        run (c, 0.01);
        c.hotCue (2);
        c.hotCueRelease (2);
        run (c, 0.5);
        rep.check (c.isPlaying() && c.audioPositionSeconds() > c.getHotCue (2) + 0.4,
                   "Hot cue en pausa: salta a la marca y sigue sonando al soltar el pad"_u);
        c.setPlaying (false);
        c.clearHotCue (2);

        // Gate cue (option): paused, hold hot cue → plays; release → back to the cue, paused.
        c.setGateCue (true);
        c.seek (10.0);
        run (c, 0.01);
        c.hotCue (2);                       // set at 10 s
        c.seek (3.0);
        run (c, 0.01);
        c.hotCue (2);                       // press while paused
        run (c, 0.5);
        const bool playedWhileHeld = c.isPlaying() && c.audioPositionSeconds() > c.getHotCue (2) + 0.4;
        c.hotCueRelease (2);
        run (c, 0.05);
        rep.check (playedWhileHeld && ! c.isPlaying() && std::abs (c.audioPositionSeconds() - c.getHotCue (2)) < 0.001,
                   "Gate cue: suena mientras se mantiene y vuelve al soltar");
        c.setGateCue (false);

        // Instant doubles: the other deck lands in the same place, tempo and play state.
        Deck other (1);
        other.prepare (sr);
        other.setTrack (ta);
        other.setPitch (0.04);
        other.seek (30.0);
        other.setPlaying (true);
        run (other, 0.3);
        Deck copy (0);
        copy.prepare (sr);
        copy.cloneFrom (other);
        run (copy, 0.01);
        run (other, 0.01);
        rep.check (copy.getTrack() == other.getTrack() && copy.isPlaying() && std::abs (copy.getPitch() - 0.04) < 1e-9
                   && std::abs (copy.audioPositionSeconds() - other.audioPositionSeconds()) < 0.02,
                   "Instant doubles copia tema, posición, tempo y estado"_u,
                   juce::String ((copy.audioPositionSeconds() - other.audioPositionSeconds()) * 1000.0, 1) + " ms");
    }

    {
        // Pitch to 0 % button: one press glides, a second press jumps.
        Deck pd (0);
        pd.prepare (sr);
        pd.setTrack (ta);
        pd.setPitchRange (0.5);
        pd.setPitch (0.2);
        pd.setPlaying (true);
        pd.pitchResetPressed();
        run (pd, 1.0);
        const double after1 = pd.getPitch();
        run (pd, 5.5);
        const double after45 = pd.getPitch();
        pd.setPitch (0.2);
        pd.pitchResetPressed();
        pd.pitchResetPressed();
        const double doubled = pd.getPitch();
        pd.setPitch (-0.1);
        pd.pitchResetPressed();
        pd.setPitch (-0.07);                         // the DJ grabs the fader: glide stops
        run (pd, 1.0);
        rep.check (after1 > 0.15 && after1 < 0.18 && std::abs (after45) < 1e-9 && doubled == 0.0 && std::abs (pd.getPitch() + 0.07) < 1e-9,
                   "Botón 0 del pitch: un toque vuelve de a poco, dos toques de una, la mano manda"_u,
                   "+20 % → " + juce::String (after1 * 100.0, 1) + " % al segundo, " + juce::String (after45 * 100.0, 1) + " % a los 6,5 s");
    }

    {
        // Grid corrector: from a BPM 0.3 off and a phase 30 ms off, back onto the kicks.
        const auto truth = Analysis::detectBeatGrid (tb->audio, tb->sampleRate);
        const BeatGrid rough { truth.bpm + 0.3, truth.firstBeatSeconds + 0.030 };
        const auto fixed = Analysis::refineGrid (tb->audio, tb->sampleRate, rough);
        const double beat = 60.0 / fixed.bpm;
        double d = std::fmod (fixed.firstBeatSeconds - truth.firstBeatSeconds, beat);
        if (d > beat / 2) d -= beat;
        if (d < -beat / 2) d += beat;
        rep.check (std::abs (fixed.bpm - truth.bpm) < 0.02 && std::abs (d) < 0.003,
                   "Ajuste automático de grilla: BPM y fase vuelven a los bombos"_u,
                   juce::String (fixed.bpm, 2) + " BPM, fase a " + juce::String (d * 1000.0, 1) + " ms");
    }

    {
        // CUE tapped quickly on a paused deck: after every release the deck is back exactly on the cue.
        juce::String bad;
        for (int variant = 0; variant < 4; ++variant)
        {
            AudioEngine eng;
            eng.prepareForTest (sr, block);
            std::vector<float> l (block), r (block), l3 (block), r3 (block);
            float* outs[4] = { l.data(), r.data(), l3.data(), r3.data() };
            auto runE = [&] (double sec) { for (int k = 0; k < (int) (sec * sr / block) + 1; ++k) eng.audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, block, {}); };
            auto& a = eng.deck (0);
            auto& b = eng.deck (1);
            a.setTrack (ta);
            b.setTrack (tb);
            b.setKeyLock (variant & 1);
            if (variant & 2) { a.setPlaying (true); b.setSync (true); }
            runE (0.2);
            b.seek (20.0);
            runE (0.05);
            b.cueDown(); b.cueUp();                       // sets the cue point here
            runE (0.05);
            const double cue = b.getCuePoint();
            double worst = 0.0;
            for (int tap = 0; tap < 12; ++tap)
            {
                b.cueDown();
                runE (0.02 + 0.03 * (tap % 4));           // 20…110 ms taps
                b.cueUp();
                runE (0.03);
                worst = juce::jmax (worst, std::abs (b.audioPositionSeconds() - cue));
                if (std::abs (b.getCuePoint() - cue) > 1e-6) std::cout << "    cue movido a " << b.getCuePoint() << " (era " << cue << ") en toque " << tap << std::endl;
            }
            if (worst > 0.002)
                bad << (variant & 1 ? "key lock" : "sin key lock") << (variant & 2 ? " + sync" : "") << ": queda a "
                    << juce::String (worst * 1000.0, 1) << " ms · ";
        }
        rep.check (bad.isEmpty(), "CUE tocado rápido: al soltar vuelve exacto al punto de cue"_u, bad.isEmpty() ? juce::String ("0 ms") : bad);
    }

    std::cout << "== AUTOMIX" << std::endl;
    {
        AudioEngine eng;
        eng.prepareForTest (sr, block);
        std::vector<float> l (block), r (block), l3 (block), r3 (block);
        float* outs[4] = { l.data(), r.data(), l3.data(), r3.data() };
        auto mkTrack = [] (const LoadedTrackPtr& lt) { auto t = std::make_shared<Track>(); t->file = lt->file; t->bpm = lt->grid().bpm; return t; };
        const auto tA = mkTrack (ta), tB = mkTrack (tb);
        AutoMix am (eng, { [&] (const TrackPtr& t, int d) { eng.deck (d).setTrack (t->file == ta->file ? ta : tb); } });
        am.setMixBeats (8);
        am.add ({ tA, tB });
        am.setRunning (true);

        const double step = 0.05;
        double t = 0.0, mixAt = -1.0, mixPosA = -1.0, longestGap = 0.0, gap = 0.0;
        bool both = false, started = false;
        while (t < 75.0)
        {
            for (int k = 0; k < (int) (step * sr / block); ++k)
            {
                eng.audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, block, {});
                float pk = 0.0f;
                for (int i = 0; i < block; ++i) pk = juce::jmax (pk, std::abs (l[(size_t) i]));
                if (started) { gap = pk < 0.01f ? gap + (double) block / sr : 0.0; longestGap = juce::jmax (longestGap, gap); }
                started |= pk > 0.05f;
            }
            am.tick();
            t += step;
            if (eng.deck (0).isPlaying() && eng.deck (1).isPlaying() && ! both)
            {
                both = true; mixAt = t; mixPosA = eng.deck (0).getPosition();
            }
            if (both && ! am.isMixing() && am.onAirDeck() == 1 && t > mixAt + 1.0) break;
        }
        const double endA = ta->lengthSeconds(), beat = 60.0 / ta->grid().bpm;
        const double before = (endA - mixPosA) / beat;
        rep.check (both && am.onAirDeck() == 1 && ! eng.deck (0).isPlaying() && eng.deck (1).isPlaying()
                   && eng.crossfader.load() > 0.99f,
                   "AUTOMIX: pasa del tema 1 al 2 sola (cruce con crossfader, el viejo se detiene)",
                   "mezcla a " + juce::String (before, 1) + " beats del final");
        rep.check (before > 7.5 && before < 12.5, "AUTOMIX: la mezcla empieza en un compás, con 8 beats o más antes del final");
        rep.check (longestGap < 0.1, "AUTOMIX: nunca se corta el sonido durante el pase",
                   "silencio máximo " + juce::String (longestGap * 1000.0, 0) + " ms");
        rep.check (eng.channel (0).eqLow.load() == 0.5f && eng.channel (1).eqLow.load() == 0.5f,
                   "AUTOMIX: los graves vuelven a su lugar después del cambio de bajos");
        am.setRunning (false);
    }

    {
        // Every AUTOMIX mode: reaches the next track, never goes silent, leaves the mixer as it was.
        juce::String bad;
        for (int m = 0; m < (int) AutoMix::Mode::numModes; ++m)
        {
            AudioEngine eng;
            eng.prepareForTest (sr, block);
            std::vector<float> l (block), r (block), l3 (block), r3 (block);
            float* outs[4] = { l.data(), r.data(), l3.data(), r3.data() };
            auto mkTrack = [] (const LoadedTrackPtr& lt) { auto t = std::make_shared<Track>(); t->file = lt->file; t->bpm = lt->grid().bpm; return t; };
            AutoMix am (eng, { [&] (const TrackPtr& t, int d) { eng.deck (d).setTrack (t->file == ta->file ? ta : tb); } });
            am.setMode ((AutoMix::Mode) m);
            am.setMixBeats (16);
            am.add ({ mkTrack (ta), mkTrack (tb) });
            am.setRunning (true);
            double t = 0.0, gap = 0.0, longestGap = 0.0;
            bool started = false, mixed = false;
            while (t < 75.0)
            {
                for (int k = 0; k < (int) (0.05 * sr / block); ++k)
                {
                    eng.audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, block, {});
                    float pk = 0.0f;
                    for (int i = 0; i < block; ++i) pk = juce::jmax (pk, std::abs (l[(size_t) i]));
                    if (started) { gap = pk < 0.01f ? gap + (double) block / sr : 0.0; longestGap = juce::jmax (longestGap, gap); }
                    started |= pk > 0.05f;
                }
                am.tick();
                t += 0.05;
                mixed |= am.isMixing();
                if (mixed && ! am.isMixing() && am.onAirDeck() == 1) break;
            }
            const bool restored = eng.channel (0).eqLow.load() == 0.5f && eng.channel (1).eqLow.load() == 0.5f
                               && eng.channel (0).eqHigh.load() == 0.5f && std::abs (eng.channel (0).filter.load()) < 1e-6f
                               && eng.channel (1).fader.load() > 0.99f && ! eng.fx (0, 0).enabled.load()
                               && eng.channel (0).xfAssign.load() == (int) ChannelStrip::XfAssign::a;
            const bool ok = mixed && am.onAirDeck() == 1 && eng.deck (1).isPlaying() && ! eng.deck (0).isPlaying()
                         && longestGap < 0.1 && restored;
            if (! ok)
                bad << AutoMix::modeName ((AutoMix::Mode) m) << (mixed ? "" : " no mezcló") << (longestGap >= 0.1 ? " silencio " + juce::String (longestGap, 2) + " s" : juce::String())
                    << (restored ? "" : " mixer sin restaurar") << " · ";
            am.setRunning (false);
        }
        rep.check (bad.isEmpty(), "AUTOMIX: los 6 modos (final, mitad, electrónica, reverb, eco, inteligente) pasan al tema siguiente sin cortes"_u,
                   bad.isEmpty() ? juce::String ("ok") : bad);
    }

    std::cout << "== Sync" << std::endl;
    {
        AudioEngine eng;
        eng.prepareForTest (sr, block);
        auto& a = eng.deck (0);
        auto& b = eng.deck (1);
        a.setTrack (ta);
        b.setTrack (tb);
        b.setPitchRange (0.16);
        b.setSync (true);                 // engaged while the leader is still stopped
        std::vector<float> l (block), r (block), l3 (block), r3 (block);
        float* outs[4] = { l.data(), r.data(), l3.data(), r3.data() };
        auto runEngine = [&] (double seconds)
        {
            const int blocks = (int) (seconds * sr / block);
            for (int k = 0; k < blocks; ++k)
                eng.audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, block, {});
        };
        a.seek (ta->grid().timeOfBeat (8) + 0.013);
        b.seek (tb->grid().timeOfBeat (20) + 0.171);    // deliberately out of phase
        a.setPlaying (true);
        runEngine (1.0);
        b.setPlaying (true);
        auto phaseErrMs = [&]
        {
            double worst = 0.0;
            for (int k = 0; k < 20; ++k)
            {
                runEngine (0.05);
                const double fa = ta->grid().beatAt (a.getPosition()), fb = tb->grid().beatAt (b.getPosition());
                double dlt = (fa - std::floor (fa)) - (fb - std::floor (fb));
                if (dlt > 0.5) dlt -= 1.0;
                if (dlt < -0.5) dlt += 1.0;
                worst = juce::jmax (worst, std::abs (dlt) * 60000.0 / 124.0);
            }
            return worst;
        };
        runEngine (0.5);
        const double e1 = phaseErrMs();
        rep.check (std::abs (b.getEffectiveBpm() - a.getEffectiveBpm()) < 0.01, "Sync iguala el tempo (124 ← 128)"_u,
                   juce::String (b.getEffectiveBpm(), 3));
        rep.check (e1 < 5.0, "Sync alinea la fase al arrancar (aunque se activó con el otro deck parado)"_u, juce::String (e1, 1) + " ms");
        runEngine (20.0);
        const double e2 = phaseErrMs();
        rep.check (e2 < 5.0, "Fase sigue enganchada tras 20 s", juce::String (e2, 1) + " ms");
        b.setKeyLock (true);
        runEngine (10.0);
        const double e3 = phaseErrMs();
        rep.check (e3 < 8.0, "Fase enganchada con key lock", juce::String (e3, 1) + " ms");

        // SYNC engaged with KEY LOCK already on (reported: the track went mute).
        {
            AudioEngine eng2;
            eng2.prepareForTest (sr, block);
            auto& x = eng2.deck (0);
            auto& y = eng2.deck (1);
            auto toneB = sineTrack (500.0, 48000.0, 60.0, 0.5f);      // continuous: any silent block is a bug
            toneB->setGrid ({ 128.0, 0.0 });
            x.setTrack (ta); y.setTrack (toneB);
            y.setPitchRange (0.16);
            y.setKeyLock (true);
            x.setPlaying (true);
            y.seek (toneB->grid().timeOfBeat (12) + 0.2);
            y.setPlaying (true);
            std::vector<float> ol (block), orr (block);
            float* o2[2] = { ol.data(), orr.data() };
            eng2.channel (0).fader = 0.0f;        // listen to deck 2 only
            for (int k = 0; k < 100; ++k) eng2.audioDeviceIOCallbackWithContext (nullptr, 0, o2, 2, block, {});
            y.setSync (true);
            double energy = 0; int silentBlocks = 0;
            for (int k = 0; k < 300; ++k)
            {
                eng2.audioDeviceIOCallbackWithContext (nullptr, 0, o2, 2, block, {});
                double bl = 0; for (int i = 0; i < block; ++i) bl += (double) ol[(size_t) i] * ol[(size_t) i];
                energy += bl;
                if (k > 20 && bl / block < 1e-4) ++silentBlocks;
            }
            rep.check (silentBlocks == 0 && energy > 0.0, "SYNC con key lock activado no mutea el tema",
                       juce::String (silentBlocks) + " bloques en silencio");
        }

        // SYNC pressed on the deck that is ON AIR: it keeps its tempo, the incoming deck adapts.
        {
            AudioEngine e4;
            e4.prepareForTest (sr, block);
            auto& onAir = e4.deck (0);
            auto& incoming = e4.deck (1);
            onAir.setTrack (ta);                         // 124 BPM, playing
            incoming.setTrack (tb);                      // 128 BPM, just loaded
            incoming.setPitchRange (0.16);
            onAir.setPlaying (true);
            std::vector<float> ql (block), qr (block);
            float* q2[2] = { ql.data(), qr.data() };
            for (int k = 0; k < 50; ++k) e4.audioDeviceIOCallbackWithContext (nullptr, 0, q2, 2, block, {});
            onAir.setSync (true);                        // pressed on the playing deck
            incoming.setSync (true);
            for (int k = 0; k < 50; ++k) e4.audioDeviceIOCallbackWithContext (nullptr, 0, q2, 2, block, {});
            incoming.setPlaying (true);
            for (int k = 0; k < 200; ++k) e4.audioDeviceIOCallbackWithContext (nullptr, 0, q2, 2, block, {});
            rep.check (std::abs (onAir.getPitch()) < 1e-12 && std::abs (incoming.getEffectiveBpm() - 124.0) < 0.01,
                       "SYNC nunca cambia el tempo del tema que está sonando; se acomoda el que entra"_u,
                       "al aire " + juce::String (onAir.getEffectiveBpm(), 2) + " · entrante "_u + juce::String (incoming.getEffectiveBpm(), 2));
        }

        // PLAY on a synced deck starts already in phase (no audible settling), and a manual
        // nudge while synced is kept, not undone.
        {
            AudioEngine e5;
            e5.prepareForTest (sr, block);
            auto& lead = e5.deck (0);
            auto& fol = e5.deck (1);
            lead.setTrack (ta); fol.setTrack (tb);
            fol.setPitchRange (0.16);
            lead.setPlaying (true);
            std::vector<float> zl (block), zr (block);
            float* z2[2] = { zl.data(), zr.data() };
            auto runE = [&] (int k) { for (int j = 0; j < k; ++j) e5.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {}); };
            auto phaseMs = [&]
            {
                const double fa = ta->grid().beatAt (lead.audioPositionSeconds()), fb = tb->grid().beatAt (fol.audioPositionSeconds());
                double dd = (fa - std::floor (fa)) - (fb - std::floor (fb));
                if (dd > 0.5) dd -= 1.0;
                if (dd < -0.5) dd += 1.0;
                return dd * 60000.0 / 124.0;
            };
            runE (30);
            fol.seek (tb->grid().timeOfBeat (30) + 0.21);
            fol.setSync (true);
            runE (5);
            fol.setPlaying (true);
            runE (1);                                         // the very first audible block
            const double first = phaseMs();
            rep.check (std::abs (first) < 1.0, "PLAY con SYNC arranca ya en fase (sin ir acomodándose)"_u, juce::String (first, 2) + " ms");

            fol.jogBend (0.5);                                // DJ nudges forward for ~0.2 s
            runE (20);
            fol.jogBend (0.0);
            runE (5);
            const double afterNudge = phaseMs();
            runE (500);                                       // ≈ 5 s later
            const double later = phaseMs();
            rep.check (std::abs (afterNudge) > 5.0 && std::abs (later - afterNudge) < 1.0,
                       "Con SYNC, una corrección manual se respeta (no se vuelve a sincronizar)"_u,
                       juce::String (afterNudge, 1) + " ms → "_u + juce::String (later, 1) + " ms");
        }

        // Heard result, not positions: A has a click on every beat (left only), B on every beat (right
        // only). Whatever way B is launched with SYNC on, its very first beat must already coincide with
        // A's and stay there — no audible settling.
        {
            auto clickTrack = [] (double bpm, double first, int channel)
            {
                auto t = std::make_shared<LoadedTrack>();
                t->sampleRate = sr;
                t->audio.setSize (2, (int) (sr * 90));
                t->audio.clear();
                for (int bt = 0;; ++bt)
                {
                    const int at = (int) std::round ((first + bt * 60.0 / bpm) * sr);
                    if (at + 64 >= t->audio.getNumSamples()) break;
                    for (int i = 0; i < 48; ++i)
                        t->audio.setSample (channel, at + i, 0.8f * std::sin ((float) i * 0.9f) * (1.0f - (float) i / 48.0f));
                }
                t->setGrid ({ bpm, first });
                return t;
            };
            auto ca = clickTrack (124.0, 0.05, 0), cb = clickTrack (128.0, 0.137, 1);
            auto onsets = [] (const std::vector<float>& x)
            {
                std::vector<size_t> o;
                size_t lastLoud = 0; bool any = false;
                for (size_t i = 0; i < x.size(); ++i)
                    if (std::abs (x[i]) > 0.02f)
                    {
                        if (! any || i - lastLoud > 3000) o.push_back (i);
                        lastLoud = i; any = true;
                    }
                return o;
            };
            struct Launch { const char* name; int how; bool keyLock; double leadPitch; };
            juce::String bad;
            double worstFirst = 0.0, worstAny = 0.0;
            for (auto L : { Launch { "PLAY", 0, true, 0.0 }, Launch { "PLAY sin key lock", 0, false, 0.0 },
                            Launch { "PLAY con el otro a +3 %", 0, true, 0.03 }, Launch { "HOT CUE", 1, true, 0.0 },
                            Launch { "SYNC con el tema andando", 2, true, 0.0 }, Launch { "SYNC andando sin key lock", 2, false, 0.0 } })   // CUE en pausa no sincroniza (golpes sueltos desde el cue): test aparte
            {
                AudioEngine e6;
                e6.prepareForTest (sr, block);
                e6.autoGain = false;
                e6.limiter().enabled = false;
                auto& da = e6.deck (0);
                auto& db = e6.deck (1);
                da.setKeyLock (L.keyLock); db.setKeyLock (L.keyLock);
                da.setTrack (ca); db.setTrack (cb);
                db.setPitchRange (0.16);
                da.setPitch (L.leadPitch);
                da.seek (3.0);
                da.setPlaying (true);
                std::vector<float> zl (block), zr (block), capL, capR;
                float* z2[2] = { zl.data(), zr.data() };
                auto runE = [&] (int k) { for (int j = 0; j < k; ++j) { e6.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {});
                                                                        capL.insert (capL.end(), zl.begin(), zl.end()); capR.insert (capR.end(), zr.begin(), zr.end()); } };
                runE (100);
                const double startAt = cb->grid().timeOfBeat (40) + 0.213;     // off-beat on purpose
                if (L.how == 2)
                {
                    db.seek (startAt);
                    db.setPlaying (true);
                    runE (37);
                    capL.clear(); capR.clear();
                    db.setSync (true);
                }
                else
                {
                    db.setSync (true);
                    db.seek (startAt);
                    if (L.how == 1) { db.hotCue (0); db.seek (startAt - 1.7); runE (3); }
                    if (L.how == 3) { runE (3); db.cueDown(); runE (2); db.cueUp(); }   // sets the cue point here
                    runE (13);
                    capL.clear(); capR.clear();
                    if (L.how == 0) db.setPlaying (true);
                    else if (L.how == 1) db.hotCue (0);
                    else { db.cueDown(); }
                }
                runE ((int) (6.0 * sr / block));
                if (L.how == 3) db.cueUp();
                const auto oa = onsets (capL), ob = onsets (capR);
                double first = 1.0e9, worst = 0.0;
                for (size_t k = 0; k < ob.size(); ++k)
                {
                    double best = 1.0e9;
                    for (auto oaK : oa) if (std::abs ((double) oaK - (double) ob[k]) < std::abs (best)) best = (double) ob[k] - (double) oaK;
                    const double ms = best / sr * 1000.0;
                    // SYNC pressed while the track is heard drags the beat into place (as VirtualDJ): only from
                    // 2.5 s on must it be in phase.
                    if (L.how == 2 && (double) ob[k] < 2.5 * sr) continue;
                    if (first > 1.0e8) first = ms;
                    worst = juce::jmax (worst, std::abs (ms));
                }
                if (ob.empty() || std::abs (first) > 1.5 || worst > 1.5)
                    bad << L.name << " (1.er beat " << juce::String (first, 1) << " ms, peor " << juce::String (worst, 1) << " ms) ";
                worstFirst = juce::jmax (worstFirst, std::abs (first));
                worstAny = juce::jmax (worstAny, worst);
            }
            rep.check (bad.isEmpty(), "SYNC: el tema sale ya en fase desde el primer beat que se oye (PLAY, HOT CUE, SYNC)"_u,
                       bad.isEmpty() ? juce::String (worstFirst, 2) + " ms el 1.er beat · peor "_u + juce::String (worstAny, 2) + " ms" : bad);
        }

        // Loading a new track with SYNC on: SYNC stays on and the new track takes the right tempo at
        // once (following the deck on air); with nothing to follow it plays at its own tempo.
        {
            AudioEngine e7;
            e7.prepareForTest (sr, block);
            auto& da = e7.deck (0);
            auto& db = e7.deck (1);
            std::vector<float> zl (block), zr (block);
            float* z2[2] = { zl.data(), zr.data() };
            auto runE = [&] (int k) { for (int j = 0; j < k; ++j) e7.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {}); };
            auto t100 = sineTrack (200.0, 48000.0, 20.0, 0.3f); t100->setGrid ({ 100.0, 0.0 });
            auto t110 = sineTrack (300.0, 48000.0, 20.0, 0.3f); t110->setGrid ({ 110.0, 0.0 });
            da.setTrack (ta); db.setTrack (tb);
            db.setPitchRange (0.5);
            da.setPlaying (true);
            db.setSync (true);
            runE (5);
            db.setTrack (t100);                               // new track while SYNC is on
            runE (2);
            const double followPitch = db.getPitch();
            const bool stillSync = db.isSyncOn();
            da.setPlaying (false);
            da.setTrack (nullptr);                            // the other deck empty: nothing to follow
            runE (5);
            db.setTrack (t110);
            runE (2);
            const double ownPitch = db.getPitch();
            rep.check (stillSync && std::abs (followPitch - (124.0 / 100.0 - 1.0)) < 1.0e-6 && std::abs (ownPitch) < 1.0e-9,
                       "Cargar con SYNC: sigue en SYNC y toma el tempo correcto al instante (o el suyo si no hay a quién seguir)"_u,
                       "sigue " + juce::String (followPitch * 100.0, 2) + " % · solo " + juce::String (ownPitch * 100.0, 2) + " %");
        }

        // SYNC always goes to the leader's real BPM, never double or half (130 with 80 → 80; 127 with 70 → 70).
        {
            juce::String got;
            bool ok = true;
            struct Case { double lead, own, want; };
            for (auto [lead, own, want] : { Case { 80, 130, 80 }, Case { 94, 127, 94 }, Case { 70, 127, 70 }, Case { 124, 127, 124 },
                                            Case { 163, 160, 163 }, Case { 160, 80, 160 } })
            {
                AudioEngine e8;
                e8.prepareForTest (sr, block);
                auto& da = e8.deck (0);
                auto& db = e8.deck (1);
                std::vector<float> zl (block), zr (block);
                float* z2[2] = { zl.data(), zr.data() };
                auto tl = sineTrack (200.0, 48000.0, 20.0, 0.3f); tl->setGrid ({ lead, 0.0 });
                auto t127 = sineTrack (300.0, 48000.0, 20.0, 0.3f); t127->setGrid ({ own, 0.0 });
                da.setTrack (tl); db.setTrack (t127);
                db.setPitchRange (1.0);
                da.setPlaying (true);
                db.setSync (true);
                for (int j = 0; j < 5; ++j) e8.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {});
                const double bpm = own * (1.0 + db.getPitch());
                ok = ok && std::abs (bpm - want) < 0.01;
                got << juce::String (lead, 0) << "→" << juce::String (bpm, 1) << " ";
            }
            rep.check (ok, "SYNC siempre al BPM real del otro, nunca al doble ni a la mitad (130 con 80 → 80; 127 con 70 → 70)"_u, got.trim());
        }

        // SYNC is a toggle: pressed off it turns on and lines the track up; pressed on it turns off, and the
        // other deck's tempo no longer moves this one.
        {
            AudioEngine e9;
            e9.prepareForTest (sr, block);
            auto& da = e9.deck (0);
            auto& db = e9.deck (1);
            std::vector<float> zl (block), zr (block);
            float* z2[2] = { zl.data(), zr.data() };
            auto runE = [&] (int k) { for (int j = 0; j < k; ++j) e9.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {}); };
            auto t1 = sineTrack (200.0, 48000.0, 30.0, 0.3f); t1->setGrid ({ 124.0, 0.0 });
            auto t2 = sineTrack (300.0, 48000.0, 30.0, 0.3f); t2->setGrid ({ 120.0, 0.0 });
            da.setTrack (t1); db.setTrack (t2);
            db.setPitchRange (0.1);
            da.setPlaying (true);
            runE (20);
            db.setPlaying (true);
            db.syncPress(); db.syncRelease();
            runE (20);
            const bool on = db.isSyncOn();
            const double synced = db.getPitch();
            db.syncPress(); db.syncRelease();                               // pressed again: off
            runE (2);
            const bool off = ! db.isSyncOn();
            da.setPitch (0.05);                                             // the other deck changes tempo
            runE (10);
            const double after = db.getPitch();
            rep.check (on && std::abs (synced - (124.0 / 120.0 - 1.0)) < 1.0e-6 && off && std::abs (after - synced) < 1.0e-9,
                       "SYNC se prende y se apaga con el mismo botón; apagado, el tempo del otro deck ya no lo mueve"_u,
                       "sync " + juce::String (synced * 100.0, 2) + " % · después " + juce::String (after * 100.0, 2) + " %");
        }

        // SYNC roles (Mariano). One deck in SYNC: it follows the other's pitch; its own fader does not move
        // the other. Both in SYNC: they are linked — the fader or the pitch reset of either moves both
        // (83 on air, a 127 track synced down to 83; its pitch reset takes both up to 127).
        {
            std::vector<float> zl (block), zr (block);
            float* z2[2] = { zl.data(), zr.data() };
            auto setup = [&] (AudioEngine& e, bool both)
            {
                e.prepareForTest (sr, block);
                auto t83 = sineTrack (200.0, 48000.0, 40.0, 0.3f); t83->setGrid ({ 83.0, 0.0 });
                auto t127 = sineTrack (300.0, 48000.0, 40.0, 0.3f); t127->setGrid ({ 127.0, 0.0 });
                e.deck (0).setTrack (t83); e.deck (1).setTrack (t127);
                e.deck (0).setPitchRange (0.5); e.deck (1).setPitchRange (0.5);
                e.deck (0).setPlaying (true);
                for (int j = 0; j < 20; ++j) e.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {});
                if (both) e.deck (0).setSync (true);          // SYNC on the deck already playing: it keeps its tempo
            };
            juce::String info;
            bool ok = true;

            {   // one deck in SYNC
                AudioEngine e; setup (e, false);
                auto runE = [&] (int k) { for (int j = 0; j < k; ++j) e.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {}); };
                auto& da = e.deck (0); auto& db = e.deck (1);
                runE (20); db.setPlaying (true); db.syncPress(); db.syncRelease(); runE (20);
                da.pitchFader (0.1); runE (5);                                   // the other's pitch moves it
                const double follow = db.getEffectiveBpm();
                db.pitchFader (0.3); runE (5);                                   // its own fader: the other stays
                const double aStays = da.getEffectiveBpm();
                ok = ok && std::abs (follow - 83.0 * 1.1) < 0.05 && std::abs (aStays - 83.0 * 1.1) < 0.05;
                info << "uno: sigue " << juce::String (follow, 1) << ", A " << juce::String (aStays, 1);
            }
            {   // both in SYNC: B's fader moves both
                AudioEngine e; setup (e, true);
                auto runE = [&] (int k) { for (int j = 0; j < k; ++j) e.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {}); };
                auto& da = e.deck (0); auto& db = e.deck (1);
                runE (20); db.setPlaying (true); db.syncPress(); db.syncRelease(); runE (20);
                db.pitchFader (100.0 / 127.0 - 1.0); runE (5);
                const double a = da.getEffectiveBpm(), b = db.getEffectiveBpm();
                da.pitchFader (0.0); runE (5);                                   // A's fader moves both too
                const double a2 = da.getEffectiveBpm(), b2 = db.getEffectiveBpm();
                ok = ok && std::abs (a - 100.0) < 0.05 && std::abs (b - 100.0) < 0.05 && std::abs (a2 - 83.0) < 0.05 && std::abs (b2 - 83.0) < 0.05;
                info << " · dos (fader B): " << juce::String (a, 1) << "/" << juce::String (b, 1) << ", (fader A) " << juce::String (a2, 1) << "/" << juce::String (b2, 1);
            }
            {   // both in SYNC: B's pitch reset climbs both to 127
                AudioEngine e; setup (e, true);
                auto runE = [&] (int k) { for (int j = 0; j < k; ++j) e.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {}); };
                auto& da = e.deck (0); auto& db = e.deck (1);
                runE (20); db.setPlaying (true); db.syncPress(); db.syncRelease(); runE (20);
                db.pitchResetPressed();
                runE ((int) (2.0 * sr / block));
                const double midA = da.getEffectiveBpm(), midB = db.getEffectiveBpm();
                runE ((int) (6.0 * sr / block));
                const double a = da.getEffectiveBpm(), b = db.getEffectiveBpm();
                ok = ok && midA > 85.0 && midA < 126.0 && std::abs (midA - midB) < 0.05 && std::abs (a - 127.0) < 0.05 && std::abs (b - 127.0) < 0.05
                        && da.isSyncOn() && db.isSyncOn();
                info << " · subida " << juce::String (midA, 1) << " → " << juce::String (a, 1) << "/" << juce::String (b, 1);
            }
            rep.check (ok, "SYNC en un deck sigue al otro; SYNC en los dos los une (pitch y vuelta a 0 mueven a los dos)"_u, info);
        }

        // Pitch fader with SYNC on (sync has the track at −10 %): the fader elsewhere does nothing; once it
        // reaches −10 % (slowly, or passing it quickly) and keeps moving, SYNC goes off and the fader rules.
        {
            Deck dk (0);
            dk.prepare (48000.0);
            auto t = sineTrack (200.0, 48000.0, 10.0, 0.3f); t->setGrid ({ 128.0, 0.0 });
            dk.setTrack (t);
            dk.setPitchRange (0.16);
            dk.audioSetPitch (-0.10);
            dk.setSync (true);
            dk.pitchFader (0.04);                       // far away: ignored
            const bool ignored = dk.isSyncOn() && std::abs (dk.getPitch() + 0.10) < 1.0e-9;
            dk.pitchFader (-0.02);
            dk.pitchFader (-0.07);
            const bool stillFar = dk.isSyncOn();
            dk.pitchFader (-0.12);                      // went across −10 %: caught
            const bool caught = ! dk.isSyncOn() && std::abs (dk.getPitch() + 0.12) < 1.0e-9;
            dk.pitchFader (-0.13);
            const bool follows = std::abs (dk.getPitch() + 0.13) < 1.0e-9;
            rep.check (ignored && stillFar && caught && follows,
                       "Pitch con SYNC: al enganchar el tempo y seguir moviéndolo, sale de SYNC y manda el fader"_u);
        }

        // A 1/32 beat loop (≈ 15 ms, shorter than the screen's smoothing): the position shown on the
        // waveform stays inside the loop, also with key lock on (its own delay), every time it is read.
        {
            juce::String bad;
            for (bool keyLock : { false, true })
            {
                Deck dk (0);
                dk.prepare (sr);
                auto t = sineTrack (200.0, 48000.0, 20.0, 0.3f); t->setGrid ({ 128.0, 0.0 });
                dk.setTrack (t);
                dk.setKeyLock (keyLock);
                dk.setPitch (0.06);
                dk.seek (4.0);
                dk.setPlaying (true);
                run (dk, 0.3);
                dk.setAutoLoop (1.0);
                for (int k = 0; k < 5; ++k) { run (dk, 0.1); dk.scaleLoop (0.5); }   // 1 → 1/32
                run (dk, 0.2);
                double worst = 0.0;
                for (int k = 0; k < 40; ++k)
                {
                    run (dk, 0.005);
                    juce::Thread::sleep (3);
                    const double p = dk.getPosition(), a = dk.getLoopStart(), b = dk.getLoopEnd();
                    worst = juce::jmax (worst, a - p, p - b);
                }
                if (worst > 1.0e-6) bad << (keyLock ? "key lock " : "") << juce::String (worst * 1000.0, 1) << " ms fuera  ";
            }
            rep.check (bad.isEmpty(), "Loop de 1/32: la onda queda sobre el loop (no se corre al achicarlo)"_u, bad);
        }

        // Drive search in the background: 400 000 songs in 8 000 folders, found by name or folder,
        // inside a sub-folder only, a newer query cancels the old one — and fast.
        {
            auto idx = std::make_shared<GoogleDrive::Index>();
            for (int f = 0; f < 8000; ++f)
                idx->folders["f" + juce::String (f)] = { f < 40 ? juce::String ("root") : "f" + juce::String (f / 40 - 1), "Pack " + juce::String (f) };
            idx->files.reserve (400000);
            for (int i = 0; i < 400000; ++i)
            {
                GoogleDrive::Entry e;
                e.id = "id" + juce::String (i);
                e.name = (i == 123456 ? juce::String ("Daddy Yankee - Gasolina (Extended).mp3") : "Artista " + juce::String (i % 5000) + " - Tema " + juce::String (i) + ".mp3");
                idx->files.push_back ({ e, "f" + juce::String (i % 8000) });
            }
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            const auto prep = DriveSearch::prepare (idx, "root", "Nube");
            const double t1 = juce::Time::getMillisecondCounterHiRes();
            DriveSearch::Result all, inside, none;
            DriveSearch::match (*prep, "root", DriveSearch::tokens ("daddy gasolina"), all, [] { return false; });
            const double t2 = juce::Time::getMillisecondCounterHiRes();
            DriveSearch::match (*prep, "f" + juce::String (123456 % 8000), DriveSearch::tokens ("gasolina"), inside, [] { return false; });
            DriveSearch::match (*prep, "f2", DriveSearch::tokens ("gasolina"), none, [] { return false; });
            DriveSearch::Result many, cut;
            DriveSearch::match (*prep, "root", DriveSearch::tokens ("tema"), many, [] { return false; });
            const bool stopped = ! DriveSearch::match (*prep, "root", DriveSearch::tokens ("tema"), cut, [] { return true; });
            const bool ok = all.total == 1 && all.hits[0].entry.id == "id123456" && all.hits[0].path.startsWith ("Nube / ")
                         && inside.total == 1 && none.total == 0 && many.total == 399999 && (int) many.hits.size() == DriveSearch::maxHits && stopped;
            rep.check (ok && t2 - t1 < 400.0, "Buscar en Drive (400 000 temas): encuentra por nombre y carpeta, dentro de una subcarpeta, se cancela y es rápido"_u,
                       "preparar " + juce::String (t1 - t0, 0) + " ms · buscar " + juce::String (t2 - t1, 0) + " ms · "
                           + juce::String (all.total) + "/" + juce::String (inside.total) + "/" + juce::String (none.total) + "/" + juce::String (many.total)
                           + "/" + juce::String ((int) stopped) + " " + (all.hits.empty() ? juce::String() : all.hits[0].path));
        }

        // A file whose extension lies (a WAV saved as .mp3, one without extension) still opens by its content.
        {
            const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("openmix-formatos");
            dir.createDirectory();
            auto t = sineTrack (440.0, 44100.0, 1.0, 0.5f);
            const auto wav = dir.getChildFile ("tono.wav");
            wav.deleteFile();
            {
                juce::WavAudioFormat w;
                std::unique_ptr<juce::OutputStream> os (wav.createOutputStream().release());
                if (auto wr = std::unique_ptr<juce::AudioFormatWriter> (w.createWriterFor (os.get(), 44100.0, 2, 16, {}, 0)))
                {
                    os.release();
                    wr->writeFromAudioSampleBuffer (t->audio, 0, t->audio.getNumSamples());
                }
            }
            const auto fake = dir.getChildFile ("tono.mp3"), bare = dir.getChildFile ("tono");
            wav.copyFileTo (fake);
            wav.copyFileTo (bare);
            juce::AudioFormatManager fm;
            AudioEngine::registerFormats (fm);
            const auto a = AudioEngine::openAudio (fm, fake), b = AudioEngine::openAudio (fm, bare);
            rep.check (a != nullptr && b != nullptr && a->lengthInSamples == 44100 && b->lengthInSamples == 44100,
                       "Formatos: un audio con la extensión equivocada o sin extensión se abre por su contenido"_u);
            dir.deleteRecursively();
        }

        // M4A (AAC and ALAC): macOS through Core Audio, Windows through Media Foundation. Linux has
        // no decoder for them.
        {
            const auto data = juce::File (__FILE__).getSiblingFile ("data");
            juce::String detail;
            bool ok = data.isDirectory();
           #if ! JUCE_LINUX
            for (auto* name : { "tone-aac.m4a", "tone-alac.m4a" })
            {
                juce::AudioFormatManager fm;
                AudioEngine::registerFormats (fm);
                const auto r = AudioEngine::openAudio (fm, data.getChildFile (name));
                double seconds = 0.0;
                float peakL = 0.0f, peakR = 0.0f;
                if (r != nullptr && r->sampleRate > 0)
                {
                    seconds = (double) r->lengthInSamples / r->sampleRate;
                    juce::AudioBuffer<float> b (2, (int) r->lengthInSamples);
                    r->read (&b, 0, b.getNumSamples(), 0, true, true);
                    peakL = b.getMagnitude (0, 0, b.getNumSamples());
                    peakR = b.getMagnitude (1, 0, b.getNumSamples());
                }
                ok = ok && r != nullptr && std::abs (seconds - 2.0) < 0.1 && peakL > 0.25f && peakR > 0.25f;
                detail << name << ": " << juce::String (seconds, 2) << " s, pico " << juce::String (peakL, 2) << "/" << juce::String (peakR, 2) << "  ";
            }
           #endif
            // The in-memory reader Windows uses, on every system.
            std::vector<float> pcm { 0.1f, -0.1f, 0.2f, -0.2f, 0.3f, -0.3f };
            const auto mem = WindowsDecoder::fromInterleaved (pcm, 2, 44100.0);
            juce::AudioBuffer<float> mb (2, 4);
            if (mem != nullptr) mem->read (&mb, 0, 4, 0, true, true);
            ok = ok && mem != nullptr && mem->lengthInSamples == 3 && std::abs (mb.getSample (0, 2) - 0.3f) < 1e-6f
                 && std::abs (mb.getSample (1, 1) + 0.2f) < 1e-6f && mb.getSample (0, 3) == 0.0f;
            rep.check (ok, "Formatos: M4A con AAC y con ALAC se abren (en Windows con los decodificadores del sistema)"_u, detail);
        }

        // Every other format through FFmpeg (shipped with OpenMix on every system): each one opens and
        // sounds right — 440 Hz on the left, 660 Hz on the right, not noise from a wrong decoder.
        {
            const auto data = juce::File (__FILE__).getSiblingFile ("data");
            juce::String detail;
            bool ok = FfmpegDecoder::available();
            if (! ok) detail = "FFmpeg no está junto al programa";
            for (auto* ext : { "wma", "opus", "wv", "tta", "ac3", "mka", "webm", "mp2", "ogg", "mpeg", "mpg", "ts", "avi", "mov" })
            {
                if (! FfmpegDecoder::available()) break;
                juce::AudioFormatManager fm;
                AudioEngine::registerFormats (fm);
                const auto file = data.getChildFile (juce::String ("tone.") + ext);
                const auto r = AudioEngine::openAudio (fm, file);
                double seconds = 0.0, hzL = 0.0, hzR = 0.0;
                if (r != nullptr && r->sampleRate > 0)
                {
                    seconds = (double) r->lengthInSamples / r->sampleRate;
                    juce::AudioBuffer<float> b (2, (int) r->lengthInSamples);
                    r->read (&b, 0, b.getNumSamples(), 0, true, true);
                    auto hz = [&] (int ch)
                    {
                        const int from = (int) (0.5 * r->sampleRate), to = (int) (1.5 * r->sampleRate);
                        int crossings = 0;
                        for (int i = from + 1; i < juce::jmin (to, b.getNumSamples()); ++i)
                            if ((b.getSample (ch, i - 1) < 0.0f) != (b.getSample (ch, i) < 0.0f)) ++crossings;
                        return crossings / 2.0;
                    };
                    hzL = hz (0); hzR = hz (1);
                }
                const bool good = Library::isAudioFile (file) && r != nullptr && std::abs (seconds - 2.0) < 0.15
                                  && std::abs (hzL - 440.0) < 12.0 && std::abs (hzR - 660.0) < 12.0;
                ok = ok && good;
                if (! good) detail << ext << ": " << juce::String (seconds, 2) << " s, " << juce::String (hzL, 0) << "/" << juce::String (hzR, 0) << " Hz  ";
            }
            FfmpegDecoder::Tags tags;
            const bool tagged = FfmpegDecoder::readTags (data.getChildFile ("tone.wma"), tags) && tags.title == "Tono WMA" && tags.artist == "OpenMix";
            if (FfmpegDecoder::available() && ! tagged) detail << "etiquetas WMA: «" << tags.title << "» «" << tags.artist << "»";
            rep.check (ok && tagged, "Formatos con FFmpeg: WMA, Opus, WavPack, TTA, AC3, MKA, WebM, MP2, Ogg, MPEG, MPG, TS, AVI y MOV suenan bien, con sus etiquetas"_u, detail);
        }

        // Video: the picture follows the deck's position (forwards, backwards, jumps), pictures with
        // transparency come premultiplied, and the clip layers blend like their modes say.
        {
            const auto data = juce::File (__FILE__).getSiblingFile ("data");
            juce::String detail;
            bool ok = VideoSource::available();
            if (! ok) detail = "FFmpeg con video no está junto al programa";
            if (ok)
            {
                // tone.mpg: 2 s at 25 frames per second; frame i is a grey of luma 30 + 4·i.
                std::atomic<double> clock { 0.0 };
                auto src = VideoSource::open (data.getChildFile ("tone.mpg"), [&clock] { return clock.load(); }, 320, 240);
                ok = src != nullptr && src->width() == 160 && src->height() == 120;
                double base = -1.0;
                auto frameAt = [&] (int index)
                {
                    clock = 0.011 + (index + 0.5) / 25.0;          // the middle of that frame (the picture starts 11 ms after the sound)
                    double est = -1.0;
                    for (int i = 0; i < 400; ++i)
                    {
                        juce::Thread::sleep (5);
                        const auto img = src->frame();
                        if (! img.isValid()) continue;
                        const double grey = img.getPixelAt (80, 60).getBrightness() * 255.0;
                        if (base < 0.0) { base = grey; est = 0.0; break; }
                        est = (grey - base) / (4.0 * 255.0 / 219.0);
                        if (std::abs (est - index) <= 0.4) break;
                    }
                    const bool good = std::abs (est - index) <= 0.4;
                    if (! good) detail << "cuadro " << index << ": se ve " << juce::String (est, 1) << "  ";
                    return good;
                };
                if (src != nullptr)
                    for (int index : { 0, 10, 25, 40, 10, 48, 2, 30 })   // forwards, backwards, jumps
                        ok = frameAt (index) && ok;
                if (src != nullptr && std::abs (src->duration() - 2.0) > 0.15) { ok = false; detail << "dura " << src->duration() << " s  "; }
                src.reset();

                // An MP3 or a song with only a cover picture has no video.
                ok = ok && ! VideoSource::hasVideo (data.getChildFile ("tone.mp2")) && VideoSource::hasVideo (data.getChildFile ("tone.mpg"));

                // PNG with transparency (overlays): premultiplied like every JUCE image.
                const auto png = juce::File::createTempFile (".png");
                {
                    juce::Image half (juce::Image::ARGB, 8, 8, true);
                    half.clear (half.getBounds(), juce::Colour (200, 40, 20).withAlpha ((juce::uint8) 128));
                    juce::FileOutputStream out (png);
                    juce::PNGImageFormat().writeImageToStream (half, out);
                }
                const auto thumb = VideoSource::thumbnail (png, 64, 64);
                png.deleteFile();
                const auto px = thumb.isValid() ? thumb.getPixelAt (4, 4) : juce::Colour();
                const bool alphaOk = thumb.isValid() && std::abs ((int) px.getAlpha() - 128) <= 2 && std::abs ((int) px.getRed() - 200) <= 4;
                if (! alphaOk) detail << "PNG: " << px.toDisplayString (true) << "  ";
                ok = ok && alphaOk;
            }

            // Blend modes on one pixel: base grey 100, layer 200 (opaque) or transparent.
            auto blendOne = [] (int mode, juce::Colour layer, float opacity)
            {
                juce::Image dst (juce::Image::ARGB, 4, 4, false), src (juce::Image::ARGB, 4, 4, true);
                dst.clear (dst.getBounds(), juce::Colour (100, 100, 100));
                src.clear (src.getBounds(), layer);
                VideoMixer::blendForTest (dst, src, mode, opacity);
                return (int) dst.getPixelAt (1, 1).getRed();
            };
            const juce::Colour grey200 (200, 200, 200), dark (10, 10, 10), clear = juce::Colours::transparentBlack;
            struct Case { int mode; juce::Colour layer; float opacity; int expect; const char* name; };
            const Case cases[] = {
                { VideoMixer::normal,     grey200, 1.0f, 200, "normal" },     { VideoMixer::normal,   grey200, 0.5f, 150, "normal 50 %" },
                { VideoMixer::normal,     clear,   1.0f, 100, "transparente" },
                { VideoMixer::add,        grey200, 1.0f, 255, "sumar" },      { VideoMixer::screen,   grey200, 1.0f, 222, "pantalla" },
                { VideoMixer::multiply,   grey200, 1.0f, 78,  "multiplicar" },{ VideoMixer::lighten,  grey200, 1.0f, 200, "aclarar" },
                { VideoMixer::darken,     grey200, 1.0f, 100, "oscurecer" },  { VideoMixer::difference, grey200, 1.0f, 100, "diferencia" },
                { VideoMixer::lumaKey,    dark,    1.0f, 100, "luma (negro)" },{ VideoMixer::lumaKey, grey200, 1.0f, 200, "luma (claro)" } };
            for (const auto& c : cases)
            {
                const int got = blendOne (c.mode, c.layer, c.opacity);
                if (std::abs (got - c.expect) > 3) { ok = false; detail << c.name << ": " << got << " (esperado " << c.expect << ")  "; }
            }
            rep.check (ok, "Video: la imagen sigue la posición del deck (también hacia atrás), PNG con transparencia y modos de fusión"_u, detail);
        }

        // Stems: RÁPIDO by default, and each deck's STEMS button switches its separation off and on.
        {
            AudioEngine se;
            const bool fastDefault = se.stemMode.load() == (int) StemMode::fast;
            se.setDeckStems (1, false);
            const bool off = ! se.deckStems[1].load() && se.deck (1).getStems() == nullptr && se.deckStems[0].load();
            se.setDeckStems (1, true);
            rep.check (fastDefault && off && se.deckStems[1].load(),
                       "Stems: modo RÁPIDO por defecto y botón STEMS por deck (apagado no separa ese deck)"_u);
        }

        // Panels: every built-in view holds every panel; layout fills the area without overlaps and keeps
        // minimums; moving a panel keeps all of them; a handle drag resizes; JSON round trip.
        {
            DockLayout::Host host;
            host.visible = [] (PanelId) { return true; };
            host.minimum = [] (PanelId p) { return p == PanelId::deckLeft || p == PanelId::deckRight ? juce::Point<int> { 300, 400 } : juce::Point<int> { 200, 60 }; };
            host.natural = [] (PanelId p, bool w) { return p == PanelId::mixer && w ? 380 : p == PanelId::waveforms && ! w ? 135 : 0; };
            auto complete = [] (const DockNode& n) { for (int p = 0; p < (int) PanelId::count; ++p) if (! n.contains ((PanelId) p)) return false; return true; };
            bool ok = true;
            for (int v = 0; v < (int) viewLayoutNames.size(); ++v)
            {
                auto tree = DockLayout::preset ((ViewLayout) v);
                ok = ok && complete (tree);
                std::vector<DockLayout::Placed> placed; std::vector<DockLayout::Handle> handles;
                const juce::Rectangle<int> area (0, 0, 1440, 860);
                DockLayout::layout (tree, area, host, placed, handles);
                ok = ok && placed.size() == (size_t) PanelId::count;
                for (size_t i = 0; i < placed.size(); ++i)
                {
                    ok = ok && area.contains (placed[i].bounds);
                    for (size_t j = i + 1; j < placed.size(); ++j) ok = ok && ! placed[i].bounds.intersects (placed[j].bounds);
                }
            }
            auto tree = DockLayout::preset (ViewLayout::openMix);
            const bool moved = DockLayout::move (tree, PanelId::library, PanelId::deckLeft, DockLayout::Zone::left) && complete (tree);
            std::vector<DockLayout::Placed> placed; std::vector<DockLayout::Handle> handles;
            DockLayout::layout (tree, { 0, 0, 1440, 860 }, host, placed, handles);
            juce::Rectangle<int> lib, deck;
            for (auto& p : placed) { if (p.panel == PanelId::library) lib = p.bounds; if (p.panel == PanelId::deckLeft) deck = p.bounds; }
            const bool leftOf = lib.getRight() <= deck.getX() && deck.getHeight() >= 400;
            // Drag the first vertical handle 40 px: the panel on its left grows by 40.
            bool dragged = false;
            for (auto& h : handles)
                if (h.vertical)
                {
                    const int before = lib.getWidth();
                    DockLayout::drag (h, 40, host);
                    DockLayout::layout (tree, { 0, 0, 1440, 860 }, host, placed, handles);
                    for (auto& p : placed) if (p.panel == PanelId::library) dragged = std::abs (p.bounds.getWidth() - (before + 40)) <= 1;
                    break;
                }
            const auto back = DockNode::fromVar (juce::JSON::parse (juce::JSON::toString (tree.toVar())));
            rep.check (ok && moved && leftOf && dragged && complete (back),
                       "Paneles: las 5 vistas acomodan todo sin superponer, mover un panel y arrastrar un borde funcionan y se guardan"_u);
        }

        // EQ kill: a double-click on HI/MID/LOW kills the band; another brings it back to the centre.
        {
            std::atomic<float> band { 0.62f };
            Knob k ("", false);
            k.setRange (0.0, 1.0);
            k.setDefault (0.5);
            k.setKillOnDoubleClick (true);
            k.bind ({ [&band] { return (double) band.load(); }, [&band] (double v) { band = (float) v; } });
            k.syncFromEngine();
            k.toggleKill();
            const bool killed = band.load() == 0.0f;
            k.toggleKill();
            rep.check (killed && std::abs (band.load() - 0.5f) < 1e-6f,
                       "EQ: doble clic corta la banda y otro doble clic la vuelve al centro"_u);
        }

        // VIDEO crossfader: AUDIO moves only the sound, VIDEO only the picture, LINK both.
        {
            AudioEngine xe;
            using T = AudioEngine::XfTarget;
            xe.crossfader = 0.0f; xe.videoCrossfader = 0.0f;
            xe.crossfaderTarget = (int) T::video;
            xe.moveCrossfader (1.0f);
            const bool videoOnly = xe.crossfader.load() == 0.0f && xe.videoCrossfader.load() == 1.0f && xe.crossfaderHandle() == 1.0f;
            xe.crossfaderTarget = (int) T::audio;
            xe.moveCrossfader (-1.0f);
            const bool audioOnly = xe.crossfader.load() == -1.0f && xe.videoCrossfader.load() == 1.0f && xe.crossfaderHandle() == -1.0f;
            xe.crossfaderTarget = (int) T::link;
            xe.moveCrossfader (0.5f);
            const bool both = xe.crossfader.load() == 0.5f && xe.videoCrossfader.load() == 0.5f;
            // LINK follows the crossfader position itself, even with both channels on THRU.
            VideoMixer vm (xe);
            xe.channel (0).xfAssign = 1; xe.channel (1).xfAssign = 1;
            xe.crossfader = 1.0f;
            const bool linkedPicture = std::abs (vm.layers().mix - 1.0f) < 1e-6f;
            xe.crossfaderTarget = (int) T::audio;
            xe.videoCrossfader = 0.0f;
            const bool audioKeepsPicture = std::abs (vm.layers().mix - 0.5f) < 1e-6f;
            rep.check (videoOnly && audioOnly && both && linkedPicture && audioKeepsPicture,
                       "Video: crossfader en VIDEO mueve solo la imagen (el audio queda en el medio), en AUDIO solo el sonido y en LINK los dos (también con canales en THRU)"_u);
        }

        // Stems: the separation arithmetic with stand-in networks (no model needed).
        {
            auto errDb = [] (const float* a, const std::vector<float>& ref)
            {
                double e = 0.0, sg = 0.0;
                for (size_t i = 0; i < ref.size(); ++i) { e += (a[i] - ref[i]) * (double) (a[i] - ref[i]); sg += ref[i] * (double) ref[i]; }
                return 10.0 * std::log10 (juce::jmax (1e-30, e) / juce::jmax (1e-30, sg));
            };
            auto makeMix = [] (int n)
            {
                std::array<std::vector<float>, 2> m { std::vector<float> ((size_t) n), std::vector<float> ((size_t) n) };
                juce::Random rnd (7);
                for (int i = 0; i < n; ++i)
                {
                    const double t = i / 44100.0;
                    m[0][(size_t) i] = (float) (0.3 * std::sin (2 * juce::MathConstants<double>::pi * 220 * t) + 0.1 * (rnd.nextFloat() - 0.5f));
                    m[1][(size_t) i] = (float) (0.3 * std::sin (2 * juce::MathConstants<double>::pi * 3300 * t) + 0.1 * (rnd.nextFloat() - 0.5f));
                }
                return m;
            };

            // Quality (HT-Demucs layout): a network that hears everything as voice gives back the track itself,
            // across the 25 % overlaps.
            {
                const int n = 900000;
                auto m = makeMix (n);
                const float* mix[2] { m[0].data(), m[1].data() };
                StemData out (n, StemMode::quality);
                StemDsp::Nets nets;
                nets.demucs = [] (const float* in, float* o)
                {
                    constexpr int N = StemDsp::demucsLen;
                    std::fill (o, o + 8 * N, 0.0f);
                    std::copy_n (in, 2 * N, o + 6 * N);        // stem 3 = vocals
                };
                StemDsp::separateAll (mix, n, out, nets);
                const double e = juce::jmax (errDb (out.read[StemData::vocals][0], m[0]), errDb (out.read[StemData::vocals][1], m[1]));
                float rest = 0.0f;
                for (int p : { (int) StemData::drums, (int) StemData::bass })
                    rest = juce::jmax (rest, out.parts[(size_t) p].getMagnitude (0, n));
                rep.check (e < -100.0 && rest == 0.0f && out.isComplete(),
                           "Stems Calidad: los tramos superpuestos reconstruyen el tema y todo queda listo"_u,
                           juce::String (e, 1) + " dB, resto " + juce::String (rest));
            }

            // Fast (Spleeter layout): STFT, masks and inverse STFT. All energy given to the voice → the voice is the track.
            {
                const int n = 44100 * 26 + 123;
                auto m = makeMix (n);
                const float* mix[2] { m[0].data(), m[1].data() };
                StemData out (n, StemMode::fast);
                StemDsp::Nets nets;
                nets.spleeter = [] (int stem, const float* in, float* o)
                {
                    const size_t c = (size_t) 2 * StemDsp::splitFrames * StemDsp::netBins;
                    if (stem == 0) std::copy_n (in, c, o); else std::fill (o, o + c, 0.0f);
                };
                StemDsp::separateAll (mix, n, out, nets);
                const double e = juce::jmax (errDb (out.read[StemData::vocals][0], m[0]), errDb (out.read[StemData::vocals][1], m[1]));
                const float rest = out.parts[StemData::drums].getMagnitude (0, n);
                rep.check (e < -60.0 && rest < 1.0e-3f && out.isComplete(),
                           "Stems Rápido: STFT, máscaras e inversa devuelven el tema por la voz"_u,
                           juce::String (e, 1) + " dB, resto " + juce::String (rest, 6));
            }

            // Deck: muting the voice removes it (a 48 kHz track with 44.1 kHz stems), and untouched stems leave
            // the track bit for bit.
            for (bool lock : { false, true })
            {
                const double fs = 48000.0, secs = 6.0;
                auto t = std::make_shared<LoadedTrack>();
                t->sampleRate = fs;
                const int n = (int) (fs * secs);
                t->audio.setSize (2, n);
                for (int i = 0; i < n; ++i)
                {
                    const double x = i / fs;
                    const float v = (float) (0.3 * std::sin (juce::MathConstants<double>::twoPi * 300.0 * x)
                                             + 0.3 * std::sin (juce::MathConstants<double>::twoPi * 2000.0 * x)
                                             + 0.2 * std::sin (juce::MathConstants<double>::twoPi * 100.0 * x));   // the "beat"
                    t->audio.setSample (0, i, v);
                    t->audio.setSample (1, i, v);
                }
                const int n44 = (int) std::ceil (n * 44100.0 / fs);
                auto st = std::make_shared<StemData> (n44, StemMode::fast);
                for (int i = 0; i < n44; ++i)
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        st->write[StemData::vocals][(size_t) ch][i] = (float) (0.3 * std::sin (juce::MathConstants<double>::twoPi * 2000.0 * i / 44100.0));
                        st->write[StemData::drums][(size_t) ch][i] = (float) (0.2 * std::sin (juce::MathConstants<double>::twoPi * 100.0 * i / 44100.0));
                    }
                for (int b = 0; b < st->numBlocks; ++b) st->ready[(size_t) b] = true;
                st->readyCount = st->numBlocks;

                auto tone = [] (const std::vector<float>& y, double f)
                {
                    double re = 0.0, im = 0.0;
                    for (size_t i = 0; i < y.size(); ++i)
                    {
                        const double ph = juce::MathConstants<double>::twoPi * f * (double) i / sr;
                        re += y[i] * std::cos (ph); im += y[i] * std::sin (ph);
                    }
                    return std::sqrt (re * re + im * im) * 2.0 / (double) y.size();
                };

                Deck plain (0), dk (1);
                for (auto* k : { &plain, &dk }) { k->prepare (sr); k->setKeyLock (lock); k->setTrack (t); }
                dk.setStems (st);
                plain.setPlaying (true);
                dk.setPlaying (true);
                const auto a = capture (plain, 1.0), b = capture (dk, 1.0);
                rep.check (a == b, juce::String ("Stems sin tocar: el deck suena igual que el tema, muestra por muestra") + (lock ? " (key lock)" : ""));

                dk.setStemMute (Deck::stemVocals, true);
                run (dk, 0.2);
                const auto c = capture (dk, 1.0);
                const double voice = tone (c, 2000.0), keep = tone (c, 300.0);
                rep.check (voice < 0.003 && keep > 0.25,
                           juce::String ("Stems: apagar la voz la saca y deja el resto (pista 48 kHz, stems 44,1 kHz)") + (lock ? " (key lock)" : ""),
                           "voz " + juce::String (voice, 4) + " · resto " + juce::String (keep, 3));

                // Stem EQ: MID left = no voice, MID right = only the voice; HIGH / LOW leave both alone here.
                dk.setStemMute (Deck::stemVocals, false);
                dk.setStemEq (true, 0.5f, 0.0f, 0.5f);
                run (dk, 0.2);
                const auto e1 = capture (dk, 1.0);
                dk.setStemEq (true, 0.5f, 1.0f, 0.5f);
                run (dk, 0.2);
                const auto e2 = capture (dk, 1.0);
                dk.setStemEq (false, 0.5f, 0.5f, 0.5f);
                run (dk, 0.2);
                const auto e3 = capture (dk, 1.0);
                rep.check (tone (e1, 2000.0) < 0.003 && tone (e1, 300.0) > 0.25 && tone (e2, 300.0) < 0.003 && tone (e2, 2000.0) > 0.25
                               && tone (e1, 100.0) > 0.17 && tone (e2, 100.0) > 0.17
                               && tone (e3, 2000.0) > 0.25 && tone (e3, 300.0) > 0.25,
                           juce::String ("EQ de stems: medios a la izquierda sin voz, a la derecha sin melodía; apagado vuelve al tema"_u) + (lock ? " (key lock)" : ""),
                           juce::String (tone (e1, 2000.0), 4) + " / " + juce::String (tone (e2, 300.0), 4));
            }
        }

        // TAP once: a bar of the grid starts where it was pressed (same BPM).
        {
            Deck dk (0);
            dk.prepare (48000.0);
            auto t = sineTrack (200.0, 48000.0, 30.0, 0.3f); t->setGrid ({ 120.0, 0.1 });
            dk.setTrack (t);
            dk.seek (7.3);
            dk.tapTempo();
            const auto g = dk.getGrid();
            const double beat = g.beatAt (7.3);
            rep.check (std::abs (g.bpm - 120.0) < 1.0e-9 && std::abs (beat - std::round (beat)) < 1.0e-6 && ((int) std::round (beat)) % 4 == 0,
                       "TAP una vez: la grilla se acomoda donde se apretó (empieza un compás, mismo BPM)"_u,
                       "beat " + juce::String (beat, 4) + " · " + juce::String (g.bpm, 2) + " BPM");
        }

        // Loops with SYNC (reported: with a ½ or ¼ beat loop, sync kept retiming and the other track
        // was cut). A loop on either deck must never make sync move a playhead that is being heard.
        {
            juce::String bad;
            int worstJumps = 0;
            for (double loopBeats : { 0.5, 0.25, 4.0 })
                for (bool loopOnLeader : { true, false })
                {
                    AudioEngine e8;
                    e8.prepareForTest (sr, block);
                    auto& da = e8.deck (0);
                    auto& db = e8.deck (1);
                    da.setTrack (ta); db.setTrack (tb);
                    db.setPitchRange (0.16);
                    std::vector<float> zl (block), zr (block);
                    float* z2[2] = { zl.data(), zr.data() };
                    auto runE = [&] (int k) { for (int j = 0; j < k; ++j) e8.audioDeviceIOCallbackWithContext (nullptr, 0, z2, 2, block, {}); };
                    da.seek (ta->grid().timeOfBeat (16) + 0.01);
                    da.setPlaying (true);
                    db.setSync (true);
                    db.seek (tb->grid().timeOfBeat (32) + 0.2);
                    runE (20);
                    db.setPlaying (true);
                    runE (100);                                        // in phase, both on air

                    auto& looper = loopOnLeader ? da : db;
                    looper.setAutoLoop (loopBeats);
                    runE (2);
                    const double loopLen = looper.getLoopEnd() - looper.getLoopStart();
                    auto& watched = db;                                // the follower: the deck sync retimes
                    const double step = (double) block / sr * (1.0 + db.getPitch());   // seconds of track per block

                    // Every block the follower advances by `step`, or (if it is the one looping) wraps by
                    // one loop length. Anything else is sync moving a playhead that is being heard.
                    int jumps = 0;
                    double prev = watched.audioPositionSeconds();
                    auto watch = [&] (int blocks, bool looping)
                    {
                        for (int k = 0; k < blocks; ++k)
                        {
                            runE (1);
                            const double now = watched.audioPositionSeconds();
                            const double moved = now - prev;
                            const bool advance = std::abs (moved - step) < 0.002;
                            const bool wrap = looping && std::abs (moved - step + loopLen) < 0.003;
                            if (! advance && ! wrap) ++jumps;
                            prev = now;
                        }
                    };
                    watch ((int) (4.0 * sr / block), ! loopOnLeader);
                    looper.exitLoop();
                    watch ((int) (3.0 * sr / block), false);            // after the loop: no catch-up jump either

                    worstJumps = juce::jmax (worstJumps, jumps);
                    if (jumps > 0)
                        bad << "loop " << juce::String (loopBeats) << " en " << (loopOnLeader ? "el que suena" : "el que entra")
                            << ": " << jumps << " saltos · ";
                }
            rep.check (bad.isEmpty(), "Con SYNC, un loop (4, ½ o ¼) en cualquier deck no corta ni corre el tema que suena"_u,
                       bad.isEmpty() ? juce::String ("0 saltos") : bad);
        }

        // Master deck: with B as master, A follows B even though A was synced first.
        a.setSync (true);
        eng.masterDeck = 1;
        b.setSync (false);
        b.setPitch (0.02);
        runEngine (0.5);
        rep.check (std::abs (a.getEffectiveBpm() - b.getEffectiveBpm()) < 0.01 && std::abs (b.getPitch() - 0.02) < 1e-9,
                   "Deck maestro: el otro deck lo sigue", juce::String (a.getEffectiveBpm(), 3) + " / " + juce::String (b.getEffectiveBpm(), 3));

        // CUE on a paused synced deck: the stab starts exactly on the cue point (no alignment);
        // PLAY afterwards aligns as usual.
        {
            eng.masterDeck = -1;
            a.setSync (false);
            a.setPlaying (true);
            b.setSync (true);
            b.setPlaying (false);
            runEngine (0.3);
            const double cueAt = tb->grid().timeOfBeat (16) + 0.137;     // deliberately off the leader's phase
            b.seek (cueAt);
            runEngine (0.1);
            b.cueDown();                                                  // sets the cue point here
            runEngine (0.05);
            b.cueDown();                                                  // held: sounds from the cue
            runEngine (0.2);
            const double heard = b.audioPositionSeconds();
            const double expected = b.getCuePoint() + 0.2 * (1.0 + b.getPitch());   // the cue as set (quantized)
            b.cueUp();
            runEngine (0.1);
            const bool stab = std::abs (heard - expected) < 0.03;

            b.setPlaying (true);
            runEngine (0.3);
            const auto ag = ta->grid(), bg = tb->grid();
            const double pa = ag.beatAt (a.audioPositionSeconds()), pb = bg.beatAt (b.audioPositionSeconds());
            double ph = (pa - std::floor (pa)) - (pb - std::floor (pb));
            if (ph > 0.5) ph -= 1.0;
            if (ph < -0.5) ph += 1.0;
            rep.check (stab && std::abs (ph) < 0.02,
                       "CUE en pausa suena desde el cue sin sincronizar; PLAY sí alinea"_u,
                       "desvío del golpe " + juce::String ((heard - expected) * 1000.0, 1) + " ms · fase al dar PLAY "
                       + juce::String (ph * 100.0, 1) + " % de beat");
            b.setPlaying (false);
            a.setPlaying (false);
        }
    }

    {
        // Songs and folders dragged from Finder / Explorer onto the library: into the collection, and
        // into the playlist shown; a folder becomes a watched folder. Several files on a deck: the
        // first song loads.
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        Library lib (fm);
        DeviceMonitor monitor;
        LibraryView view (lib, engine, monitor);
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("openmix-arrastre");
        dir.deleteRecursively();
        dir.getChildFile ("sub").createDirectory();
        const auto s1 = dir.getChildFile ("uno.wav"), s2 = dir.getChildFile ("sub").getChildFile ("dos.WAV"), txt = dir.getChildFile ("nota.txt");
        trackA.copyFileTo (s1);
        trackA.copyFileTo (s2);
        txt.replaceWithText ("x");
        const int list = lib.createPlaylist ("Arrastre");
        view.selectSource ({ LibraryView::Source::Kind::playlist, list });
        const bool wants = view.isInterestedInFileDrag ({ txt.getFullPathName(), s1.getFullPathName() })
                           && ! view.isInterestedInFileDrag ({ txt.getFullPathName() });
        view.filesDropped ({ s1.getFullPathName(), txt.getFullPathName(), dir.getChildFile ("sub").getFullPathName() }, 0, 0);
        const auto& paths = lib.playlists()[(size_t) list].paths;
        const bool inPlaylist = paths.size() == 2 && paths.contains (s1.getFullPathName()) && paths.contains (s2.getFullPathName());
        const bool inCollection = lib.find (s1.getFullPathName()) != nullptr && lib.find (s2.getFullPathName()) != nullptr
                                  && lib.find (txt.getFullPathName()) == nullptr;
        // A search typed, then another folder chosen (on screen or with the knob): the search is gone there.
        view.typeSearch ("zzz-nada");
        const bool filtered = view.visibleTracks().empty();
        view.selectSource ({ LibraryView::Source::Kind::collection });
        const bool searchCleared = filtered && view.searchText().isEmpty() && ! view.visibleTracks().empty();
        view.filesDropped ({ dir.getFullPathName() }, 0, 0);
        const bool watched = lib.folders().contains (dir);
        DeckView deckView (engine, 0);
        juce::File loaded;
        deckView.onLoadRequest = [&loaded] (const juce::File& f) { loaded = f; };
        const bool deckWants = deckView.isInterestedInFileDrag ({ txt.getFullPathName(), s2.getFullPathName(), s1.getFullPathName() });
        deckView.filesDropped ({ txt.getFullPathName(), s2.getFullPathName(), s1.getFullPathName() }, 0, 0);
        rep.check (wants && inPlaylist && inCollection && watched && deckWants && loaded == s2 && searchCleared,
                   "Arrastrar desde el explorador: temas y carpetas a la colección y a la playlist; varios archivos a un deck; la búsqueda se borra al cambiar de carpeta"_u,
                   juce::String ((int) wants) + juce::String ((int) inPlaylist) + juce::String ((int) inCollection) + juce::String ((int) watched)
                       + juce::String ((int) deckWants) + " " + loaded.getFileName());
        lib.removeFolder (dir);
        lib.deletePlaylist (list);
        dir.deleteRecursively();
    }

    {
        // A track analysed in the EXPLORADOR (outside the collection) keeps that analysis when it is
        // loaded and joins the collection: it is not analysed again.
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        Library lib (fm);
        auto t = std::make_shared<Track>();
        t->file = trackA;
        t->bpm = 123.0;
        t->firstBeat = 0.2;
        t->analysis = Track::Analysis::done;
        const int queued = lib.pendingAnalysisCount();
        const auto added = lib.addTrack (t);
        rep.check (added == t && added->bpm == 123.0 && added->analysis == Track::Analysis::done
                   && lib.pendingAnalysisCount() == queued && lib.find (t->path()) == t,
                   "Tema analizado en el Explorador: al cargarlo no se vuelve a analizar"_u);
    }

    {
        const auto sampleFile = juce::File::createTempFile (".wav");
        juce::WavAudioFormat wav;
        auto options = juce::AudioFormatWriterOptions{}.withSampleRate (22050.0).withNumChannels (1).withBitsPerSample (16);
        std::unique_ptr<juce::OutputStream> stream = sampleFile.createOutputStream();
        auto writer = wav.createWriterFor (stream, options);
        juce::AudioBuffer<float> source (1, 64);
        for (int i = 0; i < source.getNumSamples(); ++i) source.setSample (0, i, 0.5f);
        const bool wrote = writer && writer->writeFromAudioSampleBuffer (source, 0, source.getNumSamples());
        writer.reset();
        Sampler sampler;
        const bool loaded = wrote && sampler.load (0, sampleFile, engine.getFormatManager());
        std::array<float, 128> left {}, right {};
        sampler.trigger (0, 2, 0.25f);
        sampler.mix (0, left.data(), right.data(), (int) left.size(), 44100.0);
        const bool correctDeck = left.front() == 0.0f && sampler.playing (0);
        sampler.mix (2, left.data(), right.data(), (int) left.size(), 44100.0);
        rep.check (loaded && correctDeck && ! sampler.playing (0)
                   && std::abs (left.back() - 0.125f) < 0.001f && left == right,
                   "Sampler: velocidad, ruteo al deck y conversión de frecuencia"_u);
        sampleFile.deleteFile();
    }

    std::cout << "== MIDI" << std::endl;
    Actions actions (engine, {});
    MidiEngine midi (actions);

    // Google Drive: every way of copying a folder's address gives its id.
    {
        const juce::String id = "1AbC_dEf-123XYZ";
        const bool ok = GoogleDrive::idFromAddress ("https://drive.google.com/drive/folders/" + id + "?usp=sharing") == id
                     && GoogleDrive::idFromAddress ("https://drive.google.com/drive/u/0/folders/" + id) == id
                     && GoogleDrive::idFromAddress ("https://drive.google.com/open?id=" + id + "&authuser=0") == id
                     && GoogleDrive::idFromAddress ("  " + id + " ") == id
                     && GoogleDrive::idFromAddress ("https://example.com/no es una carpeta").isEmpty()
                     && GoogleDrive::linksIn ("Carpeta A\n➡️ https://tinyurl.com/ejemplo1\n\nCarpeta B\n➡️  https://bit.ly/ejemplo2\n"
                                              "ver: https://drive.google.com/drive/u/0/shared-with-me.")
                            == juce::StringArray { "https://tinyurl.com/ejemplo1", "https://bit.ly/ejemplo2",
                                                   "https://drive.google.com/drive/u/0/shared-with-me" }
                     && GoogleDrive::isAudioName ("Tema.MP3") && ! GoogleDrive::isAudioName ("foto.jpg");
        rep.check (ok, "Google Drive: el enlace de una carpeta (cualquier forma de copiarlo) da su id"_u);
    }

    // Google Drive search: a song deep in the sub-folders belongs to every folder above it, with its path.
    {
        GoogleDrive::Index x;
        x.folders["a"] = { "root", "Cumbia" };
        x.folders["b"] = { "a", "2024" };
        x.folders["c"] = { "root", "House" };
        const bool ok = x.contains ("b", "root") && x.contains ("b", "a") && x.contains ("b", "b")
                     && ! x.contains ("b", "c") && ! x.contains ("c", "a")
                     && x.pathOf ("b", "root") == "Cumbia / 2024" && x.pathOf ("root", "root").isEmpty();
        rep.check (ok, "Google Drive: buscar en una carpeta incluye todas sus subcarpetas, con la ruta de cada tema"_u);
    }

    // Mapping assistant: every phrase of the training and the unseen sets is understood
    // (function, deck and SHIFT layer).
    {
        MapAssistant assistant (actions);
        for (auto* set : { "intent_corpus.tsv", "intent_holdout.tsv", "intent_holdout2.tsv", "intent_holdout3.tsv" })
        {
            const auto file = juce::File (__FILE__).getSiblingFile (set);
            int ok = 0, total = 0; juce::StringArray wrong;
            for (auto line : juce::StringArray::fromLines (file.loadFileAsString()))
            {
                auto f = juce::StringArray::fromTokens (line, "\t", "");
                if (line.trim().isEmpty() || line.startsWithChar ('#') || f.size() < 2) continue;
                ++total;
                const auto r = assistant.interpret (f[0], 1);
                const int wantDeck = f.size() > 2 && f[2].isNotEmpty() ? f[2].getIntValue() : -3;
                const bool good = ! r.empty() && r[0].action == f[1] && (wantDeck == -3 || r[0].deck == wantDeck) && r[0].shift == (f.size() > 3 && f[3] == "S");
                if (good) ++ok; else wrong.add (f[0]);
            }
            rep.check (total > 0 && ok == total, "Asistente de mapeo ("_u + set + "): " + juce::String (ok) + " / " + juce::String (total) + " frases bien",
                       wrong.joinIntoString (" · "));
        }
    }
    std::vector<MidiBinding> b;
    MidiBinding play; play.device = "Test"; play.channel = 1; play.kind = MidiBinding::Kind::note; play.number = 11; play.action = "play_pause"; play.deck = 1;
    MidiBinding vol;  vol.device = "Test"; vol.channel = 1; vol.kind = MidiBinding::Kind::cc; vol.number = 19; vol.encoding = MidiBinding::Encoding::absolute7; vol.action = "volume"; vol.deck = 1;
    MidiBinding jog;  jog.device = "Test"; jog.channel = 2; jog.kind = MidiBinding::Kind::cc; jog.number = 33; jog.encoding = MidiBinding::Encoding::relativeOffset; jog.action = "jog"; jog.deck = 1; jog.scale = 1.0f / 512.0f;
    MidiBinding shift; shift.device = "Test"; shift.channel = 1; shift.kind = MidiBinding::Kind::note; shift.number = 63; shift.action = "shift"; shift.deck = -1;
    MidiBinding shPlay = play; shPlay.shift = true; shPlay.action = "reverse";
    b = { play, vol, jog, shift, shPlay };
    midi.setBindings (b);

    auto& d2 = engine.deck (1);
    d2.prepare (sr);
    d2.setTrack (tb);

    midi.inject ("Test", juce::MidiMessage::noteOn (1, 11, (juce::uint8) 127));
    midi.inject ("Test", juce::MidiMessage::noteOff (1, 11));
    rep.check (d2.isPlaying(), "Nota → play_pause en deck 2"_u);

    // The first move of a fader takes the controller's position (OpenMix starts where the controller is);
    // after that, a fader moved on screen is only grabbed back when the controller reaches it.
    engine.channel (1).fader = 1.0f;
    midi.inject ("Test", juce::MidiMessage::controllerEvent (1, 19, 30));
    rep.check (std::abs (engine.channel (1).fader.load() - 30.0f / 127.0f) < 0.01f, "Primer movimiento: el programa toma la posición del controlador"_u);
    engine.channel (1).fader = 1.0f;                          // moved on screen
    midi.inject ("Test", juce::MidiMessage::controllerEvent (1, 19, 34));
    rep.check (std::abs (engine.channel (1).fader.load() - 1.0f) < 1e-6f, "Soft takeover: fader lejos no salta");
    midi.inject ("Test", juce::MidiMessage::controllerEvent (1, 19, 127));
    midi.inject ("Test", juce::MidiMessage::controllerEvent (1, 19, 64));
    rep.check (std::abs (engine.channel (1).fader.load() - 64.0f / 127.0f) < 0.01f, "Fader tomado sigue el control", juce::String (engine.channel (1).fader.load(), 3));

    d2.setPlaying (false);
    run (d2, 0.05);
    const double jp = d2.getPosition();
    for (int i = 0; i < 64; ++i) midi.inject ("Test", juce::MidiMessage::controllerEvent (2, 33, 65)); // +64 ticks = 1/8 rev
    rep.check (std::abs (d2.getPosition() - (jp + 1.8 / 8.0)) < 0.02, "Jog relativo (offset 64) mueve 1/8 de vuelta", juce::String (d2.getPosition() - jp, 3));

    midi.inject ("Test", juce::MidiMessage::noteOn (1, 63, (juce::uint8) 127));
    midi.inject ("Test", juce::MidiMessage::noteOn (1, 11, (juce::uint8) 127));
    rep.check (d2.isReverse() && ! d2.isPlaying(), "SHIFT + botón dispara la capa shift"_u);
    midi.inject ("Test", juce::MidiMessage::noteOff (1, 63));

    {
        // MIDI learn of a high-resolution knob (coarse CC 2 + fine CC 34 per move): one 14-bit control,
        // not the fine half alone (which would make it jump from end to end).
        midi.setBindings ({});
        bool learnt = false;
        MidiBinding got;
        midi.startLearn ("effect_wet_1", 0, false, [&] (const MidiBinding& x) { learnt = true; got = x; });
        midi.inject ("Learn", juce::MidiMessage::controllerEvent (2, 34, 90));
        midi.inject ("Learn", juce::MidiMessage::controllerEvent (2, 2, 64));
        midi.inject ("Learn", juce::MidiMessage::controllerEvent (2, 34, 10));
        midi.finishLearnNow();
        rep.check (learnt && got.number == 2 && got.lsbNumber == 34 && got.encoding == MidiBinding::Encoding::absolute14,
                   "Aprender control: una perilla de alta resolución (CC grueso + fino) queda como un solo control de 14 bits"_u,
                   juce::String (got.number) + "/" + juce::String (got.lsbNumber));
        bool learnt7 = false;
        MidiBinding got7;
        midi.startLearn ("effect_wet_1", 1, false, [&] (const MidiBinding& x) { learnt7 = true; got7 = x; });
        midi.inject ("Learn", juce::MidiMessage::controllerEvent (2, 40, 90));
        midi.finishLearnNow();
        rep.check (learnt7 && got7.number == 40 && got7.lsbNumber < 0 && got7.encoding == MidiBinding::Encoding::absolute7,
                   "Aprender control: una perilla común (un solo CC) queda de 7 bits"_u);

        // BEAT FX from each deck's own controls: ON sends it to that deck; each knob only moves the level
        // while the effect is on its deck (two knobs never fight).
        auto& bx = engine.beatFx();
        bx.on = false;
        bx.target = AudioEngine::BeatFxSection::master;
        actions.trigger ("beat_fx_on_deck", 0, 1.0f);
        const bool onLeft = bx.on.load() && bx.target.load() == AudioEngine::BeatFxSection::ch1;
        actions.trigger ("beat_fx_level_deck", 0, 0.8f);
        actions.trigger ("beat_fx_level_deck", 1, 0.1f);                     // the other deck's knob: ignored
        const bool levelLeft = std::abs (bx.level.load() - 0.8f) < 1e-6f;
        actions.trigger ("beat_fx_on_deck", 1, 1.0f);                        // now on the right deck
        const bool movedRight = bx.on.load() && bx.target.load() == AudioEngine::BeatFxSection::ch2;
        actions.trigger ("beat_fx_on_deck", 1, 1.0f);                        // again: off
        rep.check (onLeft && levelLeft && movedRight && ! bx.on.load() && actions.find ("beat_fx_on") != nullptr && ! actions.find ("beat_fx_on")->perDeck,
                   "BEAT FX por deck: ON lo manda a ese deck, la perilla de cada deck solo mueve el nivel cuando el efecto está en su deck"_u);

        // The FX unit of each side works on the deck shown there: on deck 3 the left unit is deck 3's.
        {
            for (int d = 0; d < AudioEngine::numDecks; ++d) engine.deckFx (d, 0).enabled = false;
            engine.showDeck (2);
            actions.trigger ("effect_active_1", 0, 1.0f);
            actions.trigger ("effect_wet_1", 0, 0.3f);
            const bool onThree = engine.deckFx (2, 0).enabled.load() && ! engine.deckFx (0, 0).enabled.load()
                                 && std::abs (engine.deckFx (2, 0).wet.load() - 0.3f) < 1e-6f;
            engine.showDeck (0);
            actions.trigger ("effect_active_1", 0, 1.0f);
            const bool onOne = engine.deckFx (0, 0).enabled.load() && engine.deckFx (2, 0).enabled.load();
            for (int d = 0; d < AudioEngine::numDecks; ++d) engine.deckFx (d, 0).enabled = false;
            rep.check (onThree && onOne, "Efectos del controlador: con el deck 3 a la vista actúan sobre el deck 3"_u);
        }
        midi.setBindings (b);
    }

    if (auto mcx = ControllerLibrary::findBundled ("Denon MCX8000"))
    {
        // MCX8000 on decks 3 / 4: its FX knobs work on the deck shown and never send the screen back to 1 / 2.
        midi.setBindings (mcx->second);
        engine.showDeck (2);
        engine.showDeck (3);
        engine.deckFx (2, 0).wet = 0.0f;
        engine.deckFx (0, 0).wet = 0.0f;
        midi.inject ("Test", juce::MidiMessage::controllerEvent (9, 0, 100));        // left FX 1 level
        midi.inject ("Test", juce::MidiMessage::controllerEvent (10, 1, 90));        // right FX 2 level
        const bool stayed = engine.visibleDeck (0) == 2 && engine.visibleDeck (1) == 3;
        const bool onShown = engine.deckFx (2, 0).wet.load() > 0.7f && engine.deckFx (0, 0).wet.load() == 0.0f
                             && engine.deckFx (3, 1).wet.load() > 0.6f;
        rep.check (stayed && onShown, "MCX8000 en decks 3 y 4: las perillas de efectos actúan ahí y no vuelven la pantalla a 1 y 2"_u,
                   "lado izq. " + juce::String (engine.visibleDeck (0) + 1) + ", der. " + juce::String (engine.visibleDeck (1) + 1));
        engine.showDeck (0);
        engine.showDeck (1);
        bool stemsPage = false;
        {
            Actions::Hooks hk;
            hk.padMode = [&] (int d, int page, const juce::String&) { stemsPage = d == 0 && page == 10; };
            Actions a2 (engine, hk);
            MidiEngine m2 (a2);
            m2.setBindings (mcx->second);
            m2.inject ("Test", juce::MidiMessage::noteOn (5, 11, (juce::uint8) 127));   // SAMPLER (deck 1)
            m2.inject ("Test", juce::MidiMessage::noteOff (5, 11));
            m2.setBindings ({});
        }
        rep.check (stemsPage, "MCX8000: el botón SAMPLER abre la página STEMS"_u);
        midi.setBindings (b);
    }

    if (auto inp = ControllerLibrary::findBundled ("DJControl Inpulse 500"))
    {
        // The Inpulse sends another message while its SHIFT is held (deck 2: channel 6). Those
        // messages have normal bindings: SHIFT held must not silence them.
        d2.setReverse (false);
        d2.setPlaying (false);
        d2.seek (20.0);
        run (d2, 0.05);
        midi.setBindings (inp->second);
        midi.inject ("Test", juce::MidiMessage::noteOn (3, 0x04, (juce::uint8) 127));     // SHIFT (deck 2)
        midi.inject ("Test", juce::MidiMessage::noteOn (6, 0x06, (juce::uint8) 127));     // SHIFT + CUE → start and play
        midi.inject ("Test", juce::MidiMessage::noteOff (6, 0x06));
        midi.inject ("Test", juce::MidiMessage::noteOff (3, 0x04));
        run (d2, 0.05);
        rep.check (d2.isPlaying() && d2.getPosition() < 2.0, "Inpulse 500: con SHIFT apretado andan las funciones de SHIFT (SHIFT + CUE vuelve al principio)"_u,
                   juce::String (d2.getPosition(), 2) + " s");
        d2.setPlaying (false);
        midi.setBindings (b);
    }

    {
        // VirtualDJ scripts, run as written.
        d2.setReverse (false);
        auto vb = [] (int ch, MidiBinding::Kind k, int num, MidiBinding::Encoding e, const char* script)
        {
            MidiBinding x; x.device = "Test"; x.channel = ch; x.kind = k; x.number = num; x.encoding = e; x.action = "vdj"; x.script = script; x.deck = 1;
            return x;
        };
        using K = MidiBinding::Kind; using E = MidiBinding::Encoding;
        auto sj = vb (3, K::cc, 2, E::relativeOffset, "jogwheel"); sj.scale = 1.0f / 512.0f;
        midi.setBindings ({ shift, vb (3, K::note, 1, E::button, "shift ? reverse : play_pause"), sj,
                            vb (3, K::note, 3, E::button, "hot_cue 3"), vb (3, K::note, 4, E::button, "loop 4"),
                            vb (3, K::cc, 5, E::absolute7, "volume"), vb (3, K::note, 6, E::button, "play ? nothing : goto_start & key +2") });
        auto tap = [&midi] (int ch, int n) { midi.inject ("Test", juce::MidiMessage::noteOn (ch, n, (juce::uint8) 127)); midi.inject ("Test", juce::MidiMessage::noteOff (ch, n)); };
        d2.setPlaying (false);
        tap (3, 1);
        const bool played = d2.isPlaying();
        midi.inject ("Test", juce::MidiMessage::noteOn (1, 63, (juce::uint8) 127));
        tap (3, 1);
        midi.inject ("Test", juce::MidiMessage::noteOff (1, 63));
        rep.check (played && d2.isReverse(), "Script de VirtualDJ «shift ? reverse : play_pause» tal cual"_u);
        d2.setReverse (false);
        d2.setPlaying (false);
        run (d2, 0.05);
        const double p0 = d2.getPosition();
        for (int i = 0; i < 64; ++i) midi.inject ("Test", juce::MidiMessage::controllerEvent (3, 2, 65));
        rep.check (std::abs (d2.getPosition() - (p0 + 1.8 / 8.0)) < 0.02, "Script «jogwheel»: el jog mueve el tema en pausa"_u, juce::String (d2.getPosition() - p0, 3));
        d2.clearHotCue (2);
        tap (3, 3);
        tap (3, 4);
        run (d2, 0.02);                                     // the loop is laid down by the audio thread
        const bool looped = d2.isLoopActive() && std::abs (d2.getLoopBeats() - 4.0) < 0.01;
        tap (3, 4);
        run (d2, 0.02);
        midi.inject ("Test", juce::MidiMessage::controllerEvent (3, 5, 64));
        d2.setKeyShift (0);
        tap (3, 6);
        rep.check (d2.getHotCue (2) >= 0.0 && looped && ! d2.isLoopActive() && std::abs (engine.channel (1).fader.load() - 64.0f / 127.0f) < 0.01f
                   && d2.getKeyShift() == 2,
                   "Scripts «hot_cue 3», «loop 4» (entra y sale), «volume» y «play ? nothing : goto_start & key +2»"_u,
                   juce::String (d2.getHotCue (2), 2) + " " + juce::String ((int) looped) + " " + juce::String ((int) d2.isLoopActive())
                   + " " + juce::String (engine.channel (1).fader.load(), 3) + " " + juce::String (d2.getKeyShift()));
        {
            // Lights and the newer verbs, straight on the engine.
            VdjScript vs (actions);
            VdjScript::Context c;
            c.deck = 1;
            d2.exitLoop();
            run (d2, 0.02);
            const auto dimLight = vs.light ("loop ? on : dim", c);
            d2.clearHotCue (0);
            const auto offCue = vs.light ("hot_cue 1 ? color 'red' : off", c);
            d2.hotCue (0);
            const auto redCue = vs.light ("hot_cue 1 ? color 'red' : off", c);
            const auto ownColour = vs.light ("hot_cue 1", c);
            engine.channel (1).eqLow = 0.7f;
            vs.run ("eq_kill_low", c);
            const bool killedLow = engine.channel (1).eqLow.load() < 0.001f;
            vs.run ("eq_kill_low", c);
            const bool restored = std::abs (engine.channel (1).eqLow.load() - 0.7f) < 0.001f;
            d2.clearHotCue (2);
            vs.run ("cue 3", c);
            c.value = 0.0f; vs.run ("cue 3", c); c.value = 1.0f;
            rep.check (dimLight.level == Actions::Led::dim && offCue.level == Actions::Led::off
                       && redCue.level == Actions::Led::on && redCue.colour == juce::Colour (0xffff0000)
                       && ownColour.level == Actions::Led::on && ! ownColour.colour.isTransparent()
                       && killedLow && restored && d2.getHotCue (2) >= 0.0,
                       "Scripts de VirtualDJ: luces «dim» / «color», color propio del hot cue, «eq_kill_low» y «cue 3»"_u);
            rep.check (VdjScript::isContinuous ("touchwheel") && ! VdjScript::isContinuous ("touchwheel_touch")
                       && VdjScript::unknownVerbs ("holding ? sync : play_pause & loop_pad 3 & beatjump_select 4 & pause_stop").isEmpty(),
                       "Scripts de VirtualDJ: «touchwheel» es el giro del jog y «…_touch» el toque; holding, loop_pad, beatjump_select…"_u);
            d2.setPlaying (false);
            d2.clearHotCue (0);
            d2.clearHotCue (2);
        }
        {
            // Decks 3 and 4: each side shows one of its two decks; 2-deck controllers follow the side,
            // controllers with their own deck buttons drive the deck they name and the screen follows.
            auto& d3 = engine.deck (2);
            d3.prepare (sr);
            d3.setTrack (tb);
            engine.showDeck (0); engine.showDeck (1);
            const bool start = engine.visibleDeck (0) == 0 && engine.visibleDeck (1) == 1 && engine.otherDeck (0) == 1;
            engine.swapSide (0);
            const bool swapped = engine.visibleDeck (0) == 2 && engine.otherDeck (1) == 2 && engine.isVisible (2) && ! engine.isVisible (0);

            MidiBinding p1; p1.device = "Two"; p1.channel = 4; p1.kind = MidiBinding::Kind::note; p1.number = 1; p1.action = "play_pause"; p1.deck = 0;
            midi.setBindings ({ p1 });
            d3.setPlaying (false); engine.deck (0).setPlaying (false);
            midi.inject ("Two", juce::MidiMessage::noteOn (4, 1, (juce::uint8) 127));
            midi.inject ("Two", juce::MidiMessage::noteOff (4, 1));
            const bool followsSide = d3.isPlaying() && ! engine.deck (0).isPlaying();
            d3.setPlaying (false);

            MidiBinding q1 = p1; q1.device = "Four";
            MidiBinding q3 = p1; q3.device = "Four"; q3.channel = 5; q3.deck = 2;
            midi.setBindings ({ q1, q3 });
            engine.showDeck (0);
            midi.inject ("Four", juce::MidiMessage::noteOn (4, 1, (juce::uint8) 127));
            midi.inject ("Four", juce::MidiMessage::noteOff (4, 1));
            const bool ownDeck = engine.deck (0).isPlaying() && ! d3.isPlaying();
            engine.deck (0).setPlaying (false);
            midi.inject ("Four", juce::MidiMessage::noteOn (5, 1, (juce::uint8) 127));
            midi.inject ("Four", juce::MidiMessage::noteOff (5, 1));
            const bool screenFollows = d3.isPlaying() && engine.visibleDeck (0) == 2;
            d3.setPlaying (false);

            VdjScript vs (actions);
            VdjScript::Context c;
            c.deck = 0;
            vs.run ("deck 3 play_pause", c);
            const bool deck3Verb = d3.isPlaying();
            d3.setPlaying (false);
            vs.run ("deck left play_pause", c);                 // left shows deck 3 now
            const bool leftVerb = d3.isPlaying();
            d3.setPlaying (false);
            vs.run ("deck 1 select", c);
            const bool selectVerb = engine.visibleDeck (0) == 0;
            actions.trigger ("deck_swap", 1, 1.0f);
            const bool swapAction = engine.visibleDeck (1) == 3 && actions.isActive ("deck_swap", 1);
            actions.trigger ("deck_swap", 1, 1.0f);
            rep.check (start && swapped && followsSide && ownDeck && screenFollows && deck3Verb && leftVerb && selectVerb
                       && swapAction && engine.visibleDeck (1) == 1,
                       "Decks 3 y 4: cambio de lado, controlador de 2 decks sigue al deck a la vista, el de 4 decks maneja el suyo y la pantalla lo sigue, scripts «deck 3» / «deck left» / «select»"_u,
                       juce::String ((int) start) + juce::String ((int) swapped) + juce::String ((int) followsSide) + juce::String ((int) ownDeck)
                       + juce::String ((int) screenFollows) + juce::String ((int) deck3Verb) + juce::String ((int) leftVerb)
                       + juce::String ((int) selectVerb) + juce::String ((int) swapAction));
            engine.showDeck (0);
            midi.setBindings (b);
        }
        rep.check (VdjScript::unknownVerbs ("shift ? hot_cue 1 : sampler_play 2 & video_fx").joinIntoString (",") == "sampler_play,video_fx"
                   && VdjScript::isContinuous ("shift ? jogwheel : jogwheel") && ! VdjScript::isContinuous ("play_pause"),
                   "Scripts de VirtualDJ: se detectan los verbos sin equivalente y los controles continuos"_u);
        d2.setPlaying (false);
        d2.setKeyShift (0);
        d2.clearHotCue (2);
        midi.setBindings (b);
    }

    {
        // Pitch fader: controllers send their lowest value at the top (−) and the highest at the bottom (+):
        // up = slower, down = faster, like the screen and club players.
        MidiBinding pf; pf.device = "Test"; pf.channel = 1; pf.kind = MidiBinding::Kind::cc; pf.number = 0;
        pf.encoding = MidiBinding::Encoding::absolute7; pf.action = "pitch"; pf.deck = 1;
        midi.setBindings ({ pf });
        d2.setSync (false);
        d2.setPitch (0.0);
        for (int v : { 64, 48, 32, 16, 0 }) midi.inject ("Test", juce::MidiMessage::controllerEvent (1, 0, v));
        const double low = d2.getPitch();
        for (int v = 0; v <= 127; v += 16) midi.inject ("Test", juce::MidiMessage::controllerEvent (1, 0, v));
        midi.inject ("Test", juce::MidiMessage::controllerEvent (1, 0, 127));
        rep.check (low < 0.0 && d2.getPitch() > 0.0, "Pitch del controlador: arriba (valor bajo) más lento, abajo (valor alto) más rápido"_u,
                   juce::String (low * 100.0, 1) + " % / " + juce::String (d2.getPitch() * 100.0, 1) + " %");
        d2.setPitch (0.0);
        midi.setBindings (b);
    }

    {
        Workspace workspace;
        workspace.laneHeight = 92;
        bool roundTrips = true;
        for (size_t i = 0; i < viewLayoutNames.size(); ++i)
        {
            workspace.layout = (ViewLayout) i;
            const auto restored = Workspace::fromVar (juce::JSON::parse (juce::JSON::toString (workspace.toVar())));
            roundTrips &= restored.layout == workspace.layout && restored.laneHeight == 92;
        }
        rep.check (roundTrips && Workspace::fromVar (juce::JSON::parse (R"({"lane":70})")).layout == ViewLayout::openMix,
                   "Vista: las cinco disposiciones se guardan y los ajustes anteriores abren en OpenMix");
    }

    {
        using Bytes = std::vector<juce::uint8>;
        const Bytes raw { 0xFF, 0x00, 0xAB };
        const Bytes packed { 0x7F, 0x01, 0x2C, 0x05 };
        const auto message = ControllerScreens::mcxMessage (0x20, 0x25, raw);
        const Bytes expected { 0xF0, 0x47, 0x20, 0x37, 0x05, 0x25, 0, 6, 0, 4, 0x7F, 0x01, 0x2C, 0x05, 0xF7 };
        rep.check (ControllerScreens::pack7 (raw) == packed && message.getSize() == expected.size()
                   && std::memcmp (message.getData(), expected.data(), expected.size()) == 0,
                   "MCX8000: encabezado, pantalla derecha y empaquetado SysEx");
    }

    std::cout << "== Todos los controladores incluidos (simulación intensiva)" << std::endl;
    {
        const int controllersFailed = simulateLibrary ({});
        rep.check (controllersFailed == 0,
                   "Controladores incluidos: cada control responde, SHIFT no se cruza, los decks reaccionan y las luces se prenden y apagan"_u);
    }

    std::cout << "== Luces del controlador" << std::endl;
    {
        DeckView view (engine, 1);
        Actions::Hooks hooks;
        hooks.padLed = [&view] (int, int pad) { return view.padLed (pad); };
        hooks.padColour = [&view] (int, int pad) { return view.padColour (pad, view.padLed (pad)); };
        Actions feedback (engine, std::move (hooks));
        MidiEngine lights (feedback);
        const auto denon = ControllerLibrary::findBundled ("MCX8000");
        std::vector<MidiBinding> mapping;
        if (denon)
            for (auto binding : denon->second)
                if (binding.deck == 1 && binding.action == "pad_1")
                {
                    binding.device = "Test";
                    mapping.push_back (binding);
                }
        int padValue = -1;
        lights.onOutput = [&padValue] (const juce::String&, const juce::MidiMessage& message)
        {
            if (message.getChannel() == 6 && message.isNoteOn() && message.getNoteNumber() == 20)
                padValue = message.getVelocity();
        };
        const auto rgb = MidiBinding::Rgb::denonMcx;
        rep.check (MidiBinding::encodeColour (rgb, juce::Colours::red, 1.0f) == 49
                   && MidiBinding::encodeColour (rgb, juce::Colours::lime, 1.0f) == 13
                   && MidiBinding::encodeColour (rgb, juce::Colours::blue, 1.0f) == 4,
                   "Paleta RGB MIDI de Denon: rojo, verde y azul");
        lights.setBindings (mapping);
        d2.clearHotCue (0);
        d2.hotCue (0);
        d2.hotCueRelease (0);
        lights.tick();
        const int colour = MidiBinding::encodeColour (rgb, Theme::hotCueColour (0), 1.0f);
        const bool followsColour = padValue == colour;
        view.showPadPage (8);
        lights.tick();
        const bool emptySample = padValue == 1;
        view.showPadPage (0);
        lights.tick();
        const bool restored = padValue == colour;
        d2.clearHotCue (0);    // Delete from OpenMix without repainting the deck first.
        lights.tick();
        rep.check (followsColour && emptySample && restored && padValue == 1,
                   "MCX8000: mismo color que OpenMix y apagado al cambiar de modo o borrar el hot cue"_u);

        // Deleting with SHIFT held: the unit ignores the light meanwhile and may repaint its own
        // colour after SHIFT is released. The off value goes out again shortly after.
        MidiBinding shift; shift.device = "Test"; shift.channel = 2; shift.kind = MidiBinding::Kind::note;
        shift.number = 99; shift.action = "shift"; shift.deck = -1; shift.ledOut = false;
        mapping.push_back (shift);
        lights.setBindings (mapping);
        d2.hotCue (0);
        d2.hotCueRelease (0);
        lights.tick();
        const bool lit = padValue == colour;
        lights.inject ("Test", juce::MidiMessage::noteOn (2, 99, (juce::uint8) 127));
        lights.tick();
        d2.clearHotCue (0);
        lights.tick();
        lights.inject ("Test", juce::MidiMessage::noteOff (2, 99));
        lights.tick();
        padValue = -1;                                   // the unit repaints its old colour: unknown here
        juce::Thread::sleep (180);
        lights.tick();
        const bool againSoon = padValue == 1;
        padValue = -1;
        juce::Thread::sleep (360);
        lights.tick();
        rep.check (lit && againSoon && padValue == 1,
                   "Luces: al soltar SHIFT se reenvían otra vez poco después (hot cue borrado queda apagado)"_u);
    }

    {
        struct Sent { int status, number, value; };
        std::vector<Sent> sent;
        midi.onOutput = [&sent] (const juce::String&, const juce::MidiMessage& m)
        {
            sent.push_back ({ m.getRawData()[0], m.getRawData()[1], m.getRawData()[2] });
        };
        auto valuesOf = [&sent] (int status, int number)
        {
            std::set<int> v;
            for (auto& s : sent) if (s.status == status && s.number == number) v.insert (s.value);
            return v;
        };

        MidiBinding cue; cue.device = "Test"; cue.channel = 1; cue.kind = MidiBinding::Kind::note; cue.number = 12; cue.action = "cue_button"; cue.deck = 1;
        cue.outChannel = 3; cue.outNumber = 50; cue.outKind = MidiBinding::Kind::note; cue.onValue = 5; cue.offValue = 1;
        MidiBinding vu; vu.device = "Test"; vu.channel = 1; vu.kind = MidiBinding::Kind::cc; vu.number = 2; vu.action = "vu_meter"; vu.deck = 1;
        vu.encoding = MidiBinding::Encoding::absolute7; vu.outputOnly = true;
        MidiBinding hc; hc.device = "Test"; hc.channel = 1; hc.kind = MidiBinding::Kind::note; hc.number = 20; hc.action = "hot_cue_1"; hc.deck = 1;
        MidiBinding hc2 = hc; hc2.action = "hot_cue_2";                        // same pad bound twice: no flicker
        b = { play, cue, vu, hc, hc2 };
        midi.setBindings (b);

        d2.setReverse (false);
        d2.setPlaying (true);
        midi.tick();
        rep.check (valuesOf (0x90, 11) == std::set<int> { 127 }, "PLAY encendido mientras suena");

        d2.setPlaying (false);
        d2.seek (10.0);
        run (d2, 0.05);
        sent.clear();
        for (int i = 0; i < 14; ++i) { midi.tick(); juce::Thread::sleep (50); }
        rep.check (valuesOf (0x90, 11) == std::set<int> { 0, 127 }, "PLAY parpadea con el tema en pausa"_u);
        rep.check (valuesOf (0x92, 50) == std::set<int> { 1, 5 }, "CUE parpadea fuera del punto de cue, en su propia nota y valores"_u);

        d2.clearHotCue (0);
        d2.clearHotCue (1);
        sent.clear();
        midi.tick();
        d2.hotCue (1); d2.hotCueRelease (1);                                  // only hot cue 2 set
        for (int i = 0; i < 4; ++i) midi.tick();
        const auto pad = valuesOf (0x90, 20);
        rep.check (pad.size() <= 1 && ! pad.count (127), "Un pad con dos funciones no titila entre ellas", juce::String ((int) pad.size()) + " valores");

        MidiBinding shiftLed; shiftLed.device = "Test"; shiftLed.channel = 1;
        shiftLed.kind = MidiBinding::Kind::note; shiftLed.number = 49; shiftLed.action = "shift";
        auto shifted = hc2; shifted.shift = true; shifted.outNumber = 21;
        midi.setBindings ({ hc2, shiftLed, shifted });
        midi.inject ("Test", juce::MidiMessage::noteOn (1, 49, (juce::uint8) 127));
        sent.clear();
        midi.tick();
        const bool bothOn = ! valuesOf (0x90, 20).count (0) && valuesOf (0x90, 21).count (127) == 1;
        d2.clearHotCue (1);
        midi.tick();
        const bool fallbackOff = valuesOf (0x90, 20).count (0) == 1;
        d2.hotCue (1);
        d2.hotCueRelease (1);
        midi.tick();
        midi.inject ("Test", juce::MidiMessage::noteOff (1, 49));
        sent.clear();
        midi.tick();
        rep.check (bothOn && fallbackOff && valuesOf (0x90, 21) == std::set<int> { 0 },
                   "SHIFT conserva las luces normales y apaga las exclusivas al soltar"_u);
        midi.setBindings (b);

        std::vector<float> loud (512, 0.9f);
        engine.channel (1).meter.push (loud.data(), loud.data(), 512);
        sent.clear();
        midi.tick();
        const auto vuNow = valuesOf (0xB0, 2);
        rep.check (! vuNow.empty() && *vuNow.rbegin() > 110, "VU del canal en el controlador", vuNow.empty() ? juce::String ("nada") : juce::String (*vuNow.rbegin()));
        bool vuTriggered = false;
        midi.onDispatch = [&vuTriggered] (const MidiBinding& x, int, float) { if (x.action == "vu_meter") vuTriggered = true; };
        midi.inject ("Test", juce::MidiMessage::controllerEvent (1, 2, 100));
        midi.onDispatch = nullptr;
        rep.check (! vuTriggered, "Una luz sin control no reacciona a mensajes entrantes");

        sent.clear();
        midi.allLightsOff();
        bool allOff = ! sent.empty();
        for (auto& x : sent) allOff &= (x.status == 0x92 ? x.value == 1 : x.value == 0);
        rep.check (allOff, "Al cerrar se apagan todas las luces", juce::String ((int) sent.size()) + " mensajes");

        const auto json = juce::JSON::toString (cue.toVar());
        const auto back = MidiBinding::fromVar (juce::JSON::parse (json));
        rep.check (back.lightNumber() == 50 && back.lightChannel() == 3 && back.onValue == 5 && back.offValue == 1
                   && MidiBinding::fromVar (vu.toVar()).outputOnly, "La salida de luz se guarda en el mapeo");

        // Importers: a table whose light answers on another message, and a "track loaded" light.
        const auto table = MappingImport::fromCsv ("PlayPause,PlayPause,Button,900B,0,1,,,9040,0,1,\n"
                                                   "LoadedIndicator,LoadedIndicator,Indicator,,,,,,,9B00,9B01,\n"
                                                   "ChannelLevel,ChannelLevel,Indicator,,,,,,B002,0,1,\n");
        int lights = 0, meters = 0, outs = 0;
        for (auto& x : table.bindings)
        {
            if (x.action == "play_pause" && x.lightNumber() == 0x40) ++outs;
            if (x.action == "load" && x.outputOnly && x.channel == 12) ++lights;
            if (x.action == "vu_meter" && x.outputOnly && x.kind == MidiBinding::Kind::cc && x.number == 2) ++meters;
        }
        rep.check (outs == 2 && lights == 2 && meters == 2, "Tabla CSV: luces en otra nota, indicador de pista cargada y VU",
                   juce::String (outs) + " / " + juce::String (lights) + " / " + juce::String (meters));

        const auto preset = MappingImport::fromPreset (R"(<MixxxControllerPreset><controller><controls>
            <control><group>[Channel1]</group><key>play</key><status>0x90</status><midino>0x0B</midino></control>
            </controls><outputs>
            <output><group>[Channel1]</group><key>play_indicator</key><status>0x91</status><midino>0x0B</midino><on>0x7E</on><off>0x01</off></output>
            <output><group>[Channel1]</group><key>end_of_track</key><status>0x90</status><midino>0x30</midino></output>
            </outputs></controller></MixxxControllerPreset>)");
        bool playLight = false, endLight = false;
        for (auto& x : preset.bindings)
        {
            playLight |= x.action == "play_pause" && x.lightChannel() == 2 && x.onValue == 0x7E && x.offValue == 1;
            endLight |= x.action == "end_warning" && x.outputOnly && x.number == 0x30;
        }
        rep.check (playLight && endLight, "Preset XML: luces de <outputs> (otro canal, valores, aviso de fin)");
        midi.onOutput = nullptr;
    }

    std::cout << "== Controladores plug and play" << std::endl;
    {
        // A library like the one on the site: index + one mapping file, served from a local folder.
        const auto site = juce::File::createTempFile ("om-ctl-site");
        site.createDirectory();
        auto entry = std::make_unique<juce::DynamicObject>();
        entry->setProperty ("id", "test-x");
        entry->setProperty ("name", "Controlador de prueba X");
        entry->setProperty ("file", "test-x.midi.json");
        auto match = std::make_unique<juce::DynamicObject>();
        match->setProperty ("midi", juce::Array<juce::var> { "Test Controller X" });
        entry->setProperty ("match", juce::var (match.release()));
        const auto driverMarker = juce::File::createTempFile ("om-driver-installed");
        auto drv = std::make_unique<juce::DynamicObject>();
        drv->setProperty ("page", "https://example.com/drivers/x");
        drv->setProperty ("detect", juce::Array<juce::var> { driverMarker.getFullPathName() });
        auto drivers = std::make_unique<juce::DynamicObject>();
        const juce::var drvVar (drv.release());
        for (auto* os : { "windows", "mac", "linux" }) drivers->setProperty (os, drvVar);
        entry->setProperty ("driver", juce::var (drivers.release()));
        auto evil = std::make_unique<juce::DynamicObject>();                       // must be ignored
        evil->setProperty ("file", "../../escape.json");
        evil->setProperty ("match", juce::JSON::parse (R"({"midi":["Unknown Box"]})"));
        auto root = std::make_unique<juce::DynamicObject>();
        root->setProperty ("version", 2);
        root->setProperty ("mappings", juce::Array<juce::var> { juce::var (entry.release()), juce::var (evil.release()) });
        site.getChildFile ("index.json").replaceWithText (juce::JSON::toString (juce::var (root.release())));
        MidiBinding p; p.device = "*"; p.channel = 1; p.kind = MidiBinding::Kind::note; p.number = 11; p.action = "play_pause"; p.deck = 0;
        auto mapping = std::make_unique<juce::DynamicObject>();
        mapping->setProperty ("version", 1);
        mapping->setProperty ("bindings", juce::Array<juce::var> { p.toVar() });
        site.getChildFile ("test-x.midi.json").replaceWithText (juce::JSON::toString (juce::var (mapping.release())));
        ControllerLibrary::setIndexUrlOverride (juce::URL (site.getChildFile ("index.json")));
        Library::dataFolder().getChildFile ("controllers").deleteRecursively();

        rep.check (ControllerLibrary::nameMatches ("2- Test Controller X MIDI 1", "Test Controller X")
                   && ControllerLibrary::nameMatches ("TEST CONTROLLER X", "Test Controller X")
                   && ! ControllerLibrary::nameMatches ("Test Controller X2", "Test Controller X")
                   && ControllerLibrary::nameMatches ("Test Controller X MK2", "Test Controller X *")
                   && ! ControllerLibrary::nameMatches ("Model X-200", "Model X-400") && ! ControllerLibrary::nameMatches ("Board 200", "Board 400")
                   && ControllerLibrary::nameMatches ("Model X-400 MIDI 1", "Model X-400"),
                   "Reconoce el modelo aunque cambie el puerto o el prefijo del sistema (y no confunde modelos parecidos)");

        ControllerLibrary lib (midi);
        const auto before = midi.bindings().size();
        const auto dev = lib.resolveNow ("Test Controller X MIDI 1");
        const bool installed = dev.status == ControllerLibrary::Status::mapped && midi.hasBindingsFor ("Test Controller X MIDI 1")
                            && midi.bindings().size() == before + 1;
        rep.check (installed, "Al enchufar un controlador conocido, su mapeo se instala solo", dev.profileName);

        auto& d1 = engine.deck (0);
        d1.prepare (sr);
        d1.setTrack (ta);
        d1.setPlaying (false);
        midi.inject ("Test Controller X MIDI 1", juce::MidiMessage::noteOn (1, 11, (juce::uint8) 127));
        midi.inject ("Test Controller X MIDI 1", juce::MidiMessage::noteOff (1, 11));
        rep.check (d1.isPlaying(), "El controlador funciona apenas se conecta (PLAY del mapeo instalado)");
        d1.setPlaying (false);

        const auto unknown = lib.resolveNow ("Unknown Box");
        rep.check (unknown.status == ControllerLibrary::Status::noMapping && ! midi.hasBindingsFor ("Unknown Box")
                   && ! site.getParentDirectory().getParentDirectory().getChildFile ("escape.json").existsAsFile(),
                   "Controlador desconocido: queda sin mapeo (y un índice malicioso no escribe fuera de la caché)"_u);

        auto own = midi.bindings();
        MidiBinding mine = p; mine.device = "My Own Box"; mine.number = 40;
        own.push_back (mine);
        midi.setBindings (own);
        const auto ownDev = lib.resolveNow ("My Own Box");
        rep.check (ownDev.status == ControllerLibrary::Status::mappedByUser, "Un mapeo hecho por el usuario nunca se reemplaza");

        // Driver: OpenMix only recommends the official page while it is missing, never downloads it.
        const auto pagesBefore = lib.missingDriverPages ({ "Test Controller X MIDI 1" });
        driverMarker.create();
        const auto pagesAfter = lib.missingDriverPages ({ "Test Controller X MIDI 1" });
        driverMarker.deleteFile();
        rep.check (pagesBefore == juce::StringArray { "https://example.com/drivers/x" } && pagesAfter.isEmpty()
                   && ! Library::dataFolder().getChildFile ("controllers").getChildFile ("drivers").exists(),
                   "Si falta el driver, recomienda la página oficial (y deja de hacerlo al instalarlo); no descarga nada"_u);

        // Built-in library: real controllers recognised by the names they announce, the right model each.
        {
            ControllerLibrary builtIn (midi);
            builtIn.setOnlineLookup (false);
            builtIn.setLocalImport (false);
            const auto inpulse = builtIn.resolveNow ("DJControl Inpulse 200");
            const auto ddj4 = builtIn.resolveNow ("DDJ-400 MIDI 1");
            const auto ddj2 = builtIn.resolveNow ("2- DDJ-200");
            const auto mt3 = builtIn.resolveNow ("Mixtrack Pro 3");
            const auto mtfx = builtIn.resolveNow ("Mixtrack Pro FX");
            rep.check (inpulse.profileName.contains ("Inpulse 200") && ddj4.profileName.contains ("DDJ-400") && ddj2.profileName.contains ("DDJ-200")
                       && mt3.profileName.contains ("(Pro) 3") && mtfx.profileName.contains ("Pro FX"),
                       "Biblioteca incluida: cada controlador se reconoce como su modelo exacto (400 ≠ 200, Pro 3 ≠ Pro FX)"_u,
                       inpulse.profileName + " · " + ddj4.profileName + " · " + ddj2.profileName);

            // Plug in the Inpulse 200 and press its PLAY: the deck starts, no setup.
            const MidiBinding* playB = nullptr;
            for (auto& mb : midi.bindings()) if (mb.device == "DJControl Inpulse 200" && mb.action == "play_pause" && mb.deck == 0 && ! mb.shift) { playB = &mb; break; }
            auto& dk = engine.deck (0);
            dk.setPlaying (false);
            if (playB != nullptr)
            {
                const auto msg = playB->kind == MidiBinding::Kind::note ? juce::MidiMessage::noteOn (playB->channel, playB->number, (juce::uint8) 127)
                                                                        : juce::MidiMessage::controllerEvent (playB->channel, playB->number, 127);
                midi.inject ("DJControl Inpulse 200", msg);
                midi.inject ("DJControl Inpulse 200", juce::MidiMessage::noteOff (playB->channel, playB->number));
            }
            rep.check (playB != nullptr && dk.isPlaying(), "Controlador de la biblioteca (Inpulse 200): se enchufa y PLAY funciona sin configurar nada");
            dk.setPlaying (false);
        }

        // Offline: the site is gone; a reconnect still works from the cache.
        site.deleteRecursively();
        lib.setOnlineLookup (false);
        ControllerLibrary again (midi);
        again.setOnlineLookup (false);
        const auto re = again.resolveNow ("Test Controller X MIDI 1");
        rep.check (re.status == ControllerLibrary::Status::mapped && re.profileName == "Controlador de prueba X",
                   "Sin internet, un controlador ya instalado se reconoce igual", re.profileName);
        ControllerLibrary::setIndexUrlOverride ({});
    }

    std::cout << "== Asistente de mapeo" << std::endl;
    {
        // A simulated controller: deck 1 on MIDI channel 1, deck 2 the same on channel 2.
        auto runWizard = [&actions] (MappingWizard& w, int deck2Channel, int deck2CueNote)
        {
            double t = 0.0;
            using M = juce::MidiMessage;
            auto press = [&] (int ch, int note) { w.feed (M::noteOn (ch, note, (juce::uint8) 127), t += 0.3); w.feed (M::noteOff (ch, note), t += 0.05); };
            auto turn = [&] (int ch, int cc, std::initializer_list<int> values) { for (int v : values) w.feed (M::controllerEvent (ch, cc, v), t += 0.02); w.poll (t += 1.0); };
            juce::ignoreUnused (actions);
            int guard = 0;
            while (w.phase() != MappingWizard::Phase::finished && ++guard < 200)
            {
                using P = MappingWizard::Phase;
                if (w.phase() == P::deckTwoProbe) { press (deck2Channel, 11); continue; }
                if (w.phase() == P::deckTwoCheck) { press (deck2Channel, deck2CueNote); continue; }
                const auto* st = w.current();
                if (st == nullptr) break;
                const int ch = w.phase() == P::deckTwoManual ? deck2Channel : 1;
                const auto a = st->action;
                if (a == "play_pause") press (ch, 11);
                else if (a == "cue_button") press (ch, 12);
                else if (a == "sync") press (ch, 13);
                else if (a.startsWith ("hot_cue_")) press (ch, 19 + a.getTrailingIntValue());
                else if (a == "loop") press (ch, 30);
                else if (a == "loop_half") press (ch, 31);
                else if (a == "loop_double") press (ch, 32);
                else if (a == "load") press (ch, 40);
                else if (a == "pfl") press (ch, 50);
                else if (a == "jog") turn (ch, 33, { 65, 65, 66, 63, 63, 62 });
                else if (a == "pitch") { for (int v = 0; v < 120; v += 8) { w.feed (M::controllerEvent (ch, 0, v), t += 0.01); w.feed (M::controllerEvent (ch, 32, 64), t += 0.01); } w.poll (t += 1.0); }
                else if (a == "gain") turn (ch, 4, { 60, 70, 80 });
                else if (a == "eq_high") turn (ch, 7, { 60, 70, 80 });
                else if (a == "eq_mid") turn (ch, 11, { 60, 70, 80 });
                else if (a == "eq_low") turn (ch, 15, { 60, 70, 80 });
                else if (a == "filter") turn (ch, 23, { 60, 70, 80 });
                else if (a == "volume") turn (ch, 19, { 20, 60, 100 });
                else if (a == "crossfader") turn (7, 31, { 10, 64, 120 });
                else if (a == "browser_scroll") turn (7, 64, { 1, 1, 127, 127 });
                else if (a == "shift") press (1, 63);
                else w.skip();                                   // master / headphones: this controller has none
            }
            return guard < 200;
        };

        MappingWizard w (actions, "Unmapped Box");
        const bool done = runWizard (w, 2, 12);
        const auto& out = w.bindings();
        auto find = [&out] (const char* action, int deck) -> const MidiBinding*
        {
            for (auto& mb : out) if (mb.action == action && mb.deck == deck) return &mb;
            return nullptr;
        };
        const int deck1 = (int) std::count_if (out.begin(), out.end(), [] (const MidiBinding& mb) { return mb.deck == 0; });
        const int deck2 = (int) std::count_if (out.begin(), out.end(), [] (const MidiBinding& mb) { return mb.deck == 1; });
        rep.check (done && w.phase() == MappingWizard::Phase::finished && deck1 == 24 && deck2 == deck1
                   && w.deckChannelOffset() == 1 && w.deckNumberOffset() == 0,
                   "Asistente: se mapea solo el deck izquierdo y el derecho se deduce (canal +1)",
                   juce::String (deck1) + " + " + juce::String (deck2) + " controles");

        const auto* jogB = find ("jog", 0);
        const auto* pitchB = find ("pitch", 1);
        const auto* browseB = find ("browser_scroll", -1);
        rep.check (jogB != nullptr && jogB->encoding == MidiBinding::Encoding::relativeOffset
                   && pitchB != nullptr && pitchB->encoding == MidiBinding::Encoding::absolute14 && pitchB->lsbNumber == 32 && pitchB->channel == 2
                   && browseB != nullptr && browseB->encoding == MidiBinding::Encoding::relativeTwos,
                   "Asistente: reconoce jog relativo, fader de 14 bits y encoder en complemento a dos",
                   (jogB ? juce::String ((int) jogB->encoding) : "-") + " / " + (pitchB ? juce::String ((int) pitchB->encoding) + " lsb " + juce::String (pitchB->lsbNumber) + " ch " + juce::String (pitchB->channel) : "-")
                   + " / " + (browseB ? juce::String ((int) browseB->encoding) : "-"));

        midi.installMapping ("Unmapped Box", out);
        auto& dB = engine.deck (1);
        dB.setPlaying (false);
        midi.inject ("Unmapped Box", juce::MidiMessage::noteOn (2, 11, (juce::uint8) 127));
        midi.inject ("Unmapped Box", juce::MidiMessage::noteOff (2, 11));
        rep.check (dB.isPlaying(), "El mapeo del asistente funciona en el deck derecho sin haberlo mapeado a mano");
        dB.setPlaying (false);

        // Decks that are not mirror images: the check fails and deck 2 is asked control by control.
        MappingWizard w2 (actions, "Odd Box");
        const bool done2 = runWizard (w2, 2, 99);
        const int odd2 = (int) std::count_if (w2.bindings().begin(), w2.bindings().end(), [] (const MidiBinding& mb) { return mb.deck == 1; });
        rep.check (done2 && odd2 == 24, "Si los decks no son espejo, el asistente pide el deck derecho control por control",
                   juce::String (odd2) + " controles del deck 2");
    }

    std::cout << "== Actualización automática" << std::endl;
    {
        rep.check (Updater::compareVersions ("1.10.0", "1.9.2") > 0 && Updater::compareVersions ("2.0", "2.0.0") == 0
                   && Updater::compareVersions ("v1.0.1", "1.0.0") > 0 && Updater::compareVersions ("1.0.0", "1.0.1") < 0,
                   "Compara versiones por número (1.10 > 1.9)"_u);

        // A published package (here: any local file) and its manifest.
        const auto dir = juce::File::createTempFile ("om-upd");
        dir.createDirectory();
        const auto pkg = dir.getChildFile ("OpenMix-9.9.9-test.bin");
        pkg.replaceWithText ("contenido de prueba");
        juce::FileInputStream hin (pkg);
        const auto sha = juce::SHA256 (hin).toHexString();
        auto manifest = [&] (const juce::String& hash)
        {
            const juce::String entry = R"({"file":")" + pkg.getFileName() + R"(","size":19,"sha256":")" + hash + R"(","url":")" + juce::URL (pkg).toString (false) + R"("})";
            return juce::JSON::parse (R"({"version":"9.9.9","notes":"x","assets":{"mac":)" + entry + R"(,"windows":)" + entry + R"(,"linux":)" + entry + "}}");
        };
        const auto good = Updater::parseManifest (manifest (sha));
        rep.check (good.has_value() && good->version == "9.9.9" && good->sha256 == sha && ! Updater::parseManifest (juce::JSON::parse ("{}")).has_value(),
                   "Lee el manifiesto de la versión publicada para este sistema"_u);

        Updater bad;
        bad.setAvailable (*Updater::parseManifest (manifest (juce::String::repeatedString ("0", 64))));
        rep.check (! bad.downloadNow() && bad.error().contains ("no coincide"),
                   "Una descarga alterada (huella distinta) se rechaza y no se instala"_u, bad.error());
        dir.deleteRecursively();
    }

    std::cout << "== Importar mapeos de otros programas" << std::endl;
    {
        // A CSV table in the same shape as the ones DJ software ships (fictional controller).
        const juce::String csv = juce::String::fromUTF8 (
            "@file,1,Test Board 2\n"
            "#name,function,type,input,deck1,deck2,deck3,deck4,output,deck1,deck2,deck3,deck4,option,comment\n"
            "Browse,Browse,Rotary,B640,,,,,,,,,,,\n"
            "Load,Load,Button,,9646,9647,,,,,,,,,\n"
            "Shift,Shift,Button,903F,0,1,,,,,,,,RO,\n"
            "PlayPause,PlayPause,Button,900B,0,1,,,900B,0,1,,,,\n"
            "PlayPause,PlayPause+Shift,Button,9047,0,1,,,,,,,,,\n"
            "Cue,Cue,Button,900C,0,1,,,900C,0,1,,,,\n"
            "Sync,Sync,Button,9058,0,1,,,,,,,,,\n"
            "JogScratch,JogScratch,JogRotate,B022,0,1,,,,,,,,RO,\n"
            "JogTouch,JogTouch,JogTouch,9036,0,1,,,,,,,,RO,\n"
            "TempoSlider,TempoSlider,KnobSliderHiRes,B000,0,1,,,,,,,,,\n"
            "ChannelFader,ChannelFader,KnobSliderHiRes,B013,0,1,,,,,,,,,\n"
            "EQHigh,EQHigh,KnobSliderHiRes,B007,0,1,,,,,,,,,\n"
            "CrossFader,CrossFader,KnobSliderHiRes,B61F,,,,,,,,,,,\n"
            "CFXParameterCH1,CFXParameterCH1,KnobSliderHiRes,B617,,,,,,,,,,,\n"
            "PAD1_HotCue,PAD1_PadMode1,Pad,9000,7,9,,,,,,,,,\n"
            "PAD1_HotCue,PAD1_PadMode1+Shift,Pad,9000,8,10,,,,,,,,,\n"
            "FX1-1On,FX1-1On,Button,9447,,,,,,,,,,,\n"
            "SmartCFX,SmartCFX,Button,9600,,,,,,,,,,,\n");
        const auto r = MappingImport::fromCsv (csv);
        auto has = [&r] (const char* act, int dk, int chn, int nm, bool sh)
        {
            return std::any_of (r.bindings.begin(), r.bindings.end(), [=] (const MidiBinding& mb)
                { return mb.action == act && mb.deck == dk && mb.channel == chn && mb.number == nm && mb.shift == sh; });
        };
        rep.check (r.controller == "Test Board 2" && has ("play_pause", 0, 1, 11, false) && has ("play_pause", 1, 2, 11, false)
                   && has ("hot_cue_1", 0, 8, 0, false) && has ("delete_hot_cue_1", 1, 11, 0, false)
                   && has ("load", 1, 7, 71, false) && has ("filter", 0, 7, 23, false) && has ("play_pause", 0, 1, 71, false)
                   && has ("beat_fx_on", 0, 5, 71, false) && r.untranslated.contains ("SmartCFX"),
                   "Tabla CSV de otro programa: decks, pads por canal, SHIFT del hardware, filtro, BEAT FX y funciones sin equivalente");
        const auto pitchRow = std::find_if (r.bindings.begin(), r.bindings.end(), [] (const MidiBinding& mb) { return mb.action == "pitch" && mb.deck == 1; });
        rep.check (pitchRow != r.bindings.end() && pitchRow->encoding == MidiBinding::Encoding::absolute14 && pitchRow->lsbNumber == 32,
                   "Los faders de alta resolución se importan como 14 bits (MSB + LSB)"_u);

        // RGB pads (Hercules: 0bRRGGGBB in the velocity) and the Inpulse 500 that ships with OpenMix.
        using RG = MidiBinding::Rgb;
        rep.check (MidiBinding::encodeColour (RG::hercules, juce::Colours::red, 1.0f) == 0x60
                   && MidiBinding::encodeColour (RG::hercules, juce::Colour (0xff00ff00), 1.0f) == 0x1C
                   && MidiBinding::encodeColour (RG::hercules, juce::Colours::blue, 1.0f) == 0x03
                   && MidiBinding::encodeColour (RG::hercules, juce::Colours::white, 1.0f) == 0x7F
                   && MidiBinding::encodeColour (RG::hercules, juce::Colours::red, 0.3f) == 0x20
                   && MidiBinding::encodeColour (RG::none, juce::Colours::red, 1.0f) < 0,
                   "Color de los pads RGB (formato Hercules)");
        const auto inpulse = ControllerLibrary::findBundled ("DJControl Inpulse 500");
        auto inp = [&inpulse] (const char* act, int dk, int chn, int nm, bool rgb)
        {
            return inpulse && std::any_of (inpulse->second.begin(), inpulse->second.end(), [=] (const MidiBinding& mb)
                { return mb.action == act && mb.deck == dk && mb.channel == chn && mb.number == nm && ! mb.shift
                         && (mb.rgb == MidiBinding::Rgb::hercules) == rgb; });
        };
        rep.check (inp ("hot_cue_1", 0, 7, 0x00, true) && inp ("delete_hot_cue_1", 0, 7, 0x08, true) && inp ("delete_hot_cue_8", 1, 8, 0x0F, true)
                   && inp ("pad_loop_3", 0, 7, 0x12, true) && inp ("pad_roll_1", 1, 8, 0x50, true) && inp ("pad_jump_8", 0, 7, 0x77, true)
                   && inp ("play_pause", 0, 2, 0x07, false) && inp ("stutter", 0, 5, 0x07, false) && inp ("jog", 1, 3, 0x0A, false)
                   && inp ("guide_tempo_ok", 0, 2, 0x2C, false) && inp ("volume", 1, 3, 0x00, false)
                   && inp ("pad_mode_loop", 0, 2, 0x10, false) && inp ("pad_mode_jump", 1, 3, 0x16, false),
                   "Hercules Inpulse 500 incluido: pads por modo con color, SHIFT + pad borra el hot cue, transporte, jog y guía de beatmatch"_u);

        // A VirtualDJ mapper of a natively supported controller: no definition on disk, so the messages
        // come from OpenMix's own mapping for that model and the user's functions go on top.
        const auto lone = MappingImport::fromMapperOnly (R"(<mapper device="DJControl Inpulse 500" version="800">
              <map value="PLAY" action="play_pause"/><map value="CUE" action="cue_stop"/>
              <map value="PAD1" action="hot_cue 2"/><map value="SYNC" action="shift ? key_match : sync"/>
              <map value="MYSTERY_BUTTON" action="play_pause"/><map value="SHIFT_CUE" action="goto_start"/>
              <map value="SHIFT" action="shift"/><map value="JOG" action="play_pause"/><map value="SHIFT_PAD3" action="delete_cue 3"/>
              <map value="PLAYLIST" action="browser_window 'playlists'"/><map value="MASTER_VOLUME" action="master_volume"/>
              <map value="PAD_MODE_HOTCUE" action="pad_page 1"/><map value="LOOP_HALVE" action="loop_half"/></mapper>)");
        auto scrL = [&lone] (const char* script, int dk, int chn, int nm)
        {
            return std::any_of (lone.bindings.begin(), lone.bindings.end(), [=] (const MidiBinding& mb)
                { return mb.action == "vdj" && mb.script == script && mb.deck == dk && mb.channel == chn && mb.number == nm; });
        };
        auto hasL = [&lone] (const char* act, int dk, int chn, int nm)
        {
            return std::any_of (lone.bindings.begin(), lone.bindings.end(), [=] (const MidiBinding& mb)
                { return mb.action == act && mb.deck == dk && mb.channel == chn && mb.number == nm; });
        };
        rep.check (lone.basedOn == "Hercules DJControl Inpulse 500" && scrL ("play_pause", 0, 2, 0x07) && scrL ("cue_stop", 1, 3, 0x06)
                   && scrL ("hot_cue 2", 0, 7, 0x00) && scrL ("shift ? key_match : sync", 0, 2, 0x05)
                   && hasL ("pad_roll_4", 0, 7, 0x53) && lone.untranslated.contains ("MYSTERY_BUTTON"),
                   "Mapper de VirtualDJ sin definición: cada script tal cual sobre el mapeo de OpenMix de ese controlador"_u);
        rep.check (hasL ("shift", 0, 2, 0x04) && ! scrL ("goto_start", 0, 2, 0x04) && scrL ("goto_start", 0, 5, 0x06)
                   && hasL ("jog", 0, 2, 0x0A) && ! scrL ("play_pause", 0, 2, 0x0A) && scrL ("delete_cue 3", 0, 7, 0x0A)
                   && hasL ("loop", 0, 2, 0x2C) && ! scrL ("browser_window 'playlists'", 0, 2, 0x07) && ! scrL ("master_volume", 0, 2, 0x00)
                   && hasL ("volume", 0, 2, 0x00) && ! scrL ("pad_page 1", 0, 2, 0x06) && ! scrL ("loop_half", 0, 2, 0x2C)
                   && lone.untranslated.contains ("PLAYLIST") && lone.untranslated.contains ("MASTER_VOLUME"),
                   "Mapper de VirtualDJ: «SHIFT_…» va al mensaje con SHIFT y no pisa el botón SHIFT, el jog no se vuelve botón, la perilla de loop entra / sale"_u);
        // A mapper of a controller whose VirtualDJ control names OpenMix knows exactly (Inpulse 500:
        // "HCINP500"): every control and every light gets its script, nothing guessed.
        {
            const auto exact = MappingImport::fromMapperOnly (R"(<mapper device="HCINP500" version="850">
                  <map value="ONINIT" action="fake_master on"/><map value="SHIFT" action="shift"/>
                  <map value="PLAY_PAUSE" action="pioneer_play"/><map value="SYNC" action="sync"/>
                  <map value="LED_SYNC" action="loaded ? is_sync"/><map value="PADMODE_LOOP" action="pad_pages 2"/>
                  <map value="PAD_LOOP_1" action="pad 1"/><map value="LOOP_IN" action="loop_in"/><map value="LOOP_IN_HELD" action="loop 4"/>
                  <map value="MASTER_VOLUME" action="master_volume"/><map value="MIXER_FX2" action="deck all filter_activate 'Echo'"/></mapper>)");
            auto has = [&exact] (const char* script, int ch, int num, bool light)
            {
                return std::any_of (exact.bindings.begin(), exact.bindings.end(), [=] (const MidiBinding& mb)
                    { return mb.action == "vdj" && mb.script == script && mb.channel == ch && mb.number == num && mb.outputOnly == light; });
            };
            rep.check (exact.basedOn == "Hercules DJControl Inpulse 500" && has ("pioneer_play", 2, 0x07, false) && has ("pioneer_play", 3, 0x07, false)
                       && has ("loaded ? is_sync", 2, 0x05, true) && has ("pad 1", 8, 0x10, false) && has ("pad_pages 2", 3, 0x10, false)
                       && has ("holding ? (loop 4) : (loop_in)", 2, 0x09, false) && has ("deck all filter_activate 'Echo'", 1, 0x15, false)
                       && exact.untranslated.contains ("MASTER_VOLUME") && ! exact.untranslated.contains ("ONINIT"),
                       "Mapper de VirtualDJ del Inpulse 500 (HCINP500): cada control y cada luz con su script exacto, sin adivinar"_u);

            // And it plays: LOOP pad mode, then pad 1 = loop of ¼ beat; PLAY plays (deck 2).
            MidiEngine m2 (actions);
            m2.setBindings (exact.bindings);
            auto& dk = engine.deck (1);
            dk.setPlaying (false);
            dk.exitLoop();
            run (dk, 0.02);
            auto tap = [&m2] (int ch, int n) { m2.inject ("Test", juce::MidiMessage::noteOn (ch, n, (juce::uint8) 127)); m2.inject ("Test", juce::MidiMessage::noteOff (ch, n)); };
            tap (3, 0x10);                                       // PADMODE_LOOP (deck 2)
            tap (8, 0x10);                                       // PAD_LOOP_1
            run (dk, 0.02);
            const bool looped = dk.isLoopActive() && std::abs (dk.getLoopBeats() - 0.25) < 0.01;
            dk.exitLoop();
            tap (3, 0x07);                                       // PLAY_PAUSE
            rep.check (looped && dk.isPlaying(), "Mapper de VirtualDJ del Inpulse 500: «pad_pages 2» + «pad 1» hace el loop del pad, «pioneer_play» reproduce"_u);
            dk.setPlaying (false);
        }

        const auto unknown = MappingImport::fromMapperOnly (R"(<mapper device="Nobody Knows This 9000"><map value="PLAY" action="play_pause"/></mapper>)");
        rep.check (unknown.bindings.empty() && unknown.missingDefinition, "Mapper sin definición de un controlador desconocido: se avisa que falta la definición"_u);

        // Definition + mapper pair (XML).
        const juce::String def = R"(<device name="TB3" type="MIDI" decks="2" drivername="Test Board 3">
              <button note="0x0B" name="PLAY" deck="1" channel="0"/><button note="0x0B" name="PLAY" deck="2" channel="1"/>
              <slider cc="0x33" ccmsb="0x13" name="VOLUME" deck="1" channel="0"/>
              <jog cc="0x22" name="JOG" deck="1" channel="0" zero="0x40"/>
              <button note="0x3F" name="SHIFT" channel="0"/></device>)";
        const juce::String mapper = R"(<mapper device="TB3" version="800">
              <map value="PLAY" action="shift ? reverse : play_pause"/><map value="VOLUME" action="volume"/>
              <map value="JOG" action="jogwheel"/><map value="SHIFT" action="shift"/></mapper>)";
        const auto x = MappingImport::fromXml (def, mapper);
        auto hasX = [&x] (const char* act, int dk, int chn, bool sh)
        {
            return std::any_of (x.bindings.begin(), x.bindings.end(), [=] (const MidiBinding& mb)
                { return mb.action == act && mb.deck == dk && mb.channel == chn && mb.shift == sh; });
        };
        auto scr = [&x] (const char* script, int dk, int chn)
        {
            return std::any_of (x.bindings.begin(), x.bindings.end(), [=] (const MidiBinding& mb)
                { return mb.action == "vdj" && mb.script == script && mb.deck == dk && mb.channel == chn && ! mb.shift; });
        };
        const auto volRow = std::find_if (x.bindings.begin(), x.bindings.end(), [] (const MidiBinding& mb) { return mb.script == "volume"; });
        const auto jogRow = std::find_if (x.bindings.begin(), x.bindings.end(), [] (const MidiBinding& mb) { return mb.script == "jogwheel"; });
        rep.check (x.controller == "Test Board 3" && scr ("shift ? reverse : play_pause", 0, 1) && scr ("shift ? reverse : play_pause", 1, 2)
                   && hasX ("shift", 0, 1, false)
                   && volRow != x.bindings.end() && volRow->encoding == MidiBinding::Encoding::absolute14 && volRow->number == 0x13 && volRow->lsbNumber == 0x33
                   && jogRow != x.bindings.end() && jogRow->encoding == MidiBinding::Encoding::relativeOffset,
                   "Definición + mapper de VirtualDJ: cada control con su script tal cual, decks, SHIFT, fader de 14 bits y jog"_u);

        // One-file XML preset, with script-driven controls named by their path.
        const juce::String preset = R"(<SomeControllerPreset schemaVersion="1"><info><name>Test Board 4</name></info>
              <controller id="TB4"><controls>
              <control><group>[Channel1]</group><key>play</key><status>0x90</status><midino>0x0B</midino><options><normal/></options></control>
              <control><group>[Channel2]</group><key>TB4.rightDeck.playButton.input</key><status>0x91</status><midino>0x0B</midino><options><script-binding/></options></control>
              <control><group>[Channel1]</group><key>TB4.leftDeck.wheelTurn</key><status>0xB0</status><midino>0x06</midino><options><script-binding/></options></control>
              <control><group>[Channel1]</group><key>TB4.leftDeck.wheelTouch</key><status>0x90</status><midino>0x06</midino><options><script-binding/></options></control>
              <control><group>[EqualizerRack1_[Channel1]_Effect1]</group><key>TB4.deckA.eqKnob[3].inputMSB</key><status>0xB0</status><midino>0x10</midino><options><script-binding/></options></control>
              <control><group>[EqualizerRack1_[Channel1]_Effect1]</group><key>TB4.deckA.eqKnob[3].inputLSB</key><status>0xB0</status><midino>0x30</midino><options><script-binding/></options></control>
              <control><group>[Channel1]</group><key>TB4.leftDeck.padSection.padPress</key><status>0x94</status><midino>0x15</midino><options><script-binding/></options></control>
              <control><group>[Channel1]</group><key>TB4.leftDeck.padSection.padPress</key><status>0x94</status><midino>0x14</midino><options><script-binding/></options></control>
              </controls></controller></SomeControllerPreset>)";
        const auto p = MappingImport::fromPreset (preset);
        auto hasP = [&p] (const char* act, int dk, int nm)
        {
            return std::any_of (p.bindings.begin(), p.bindings.end(), [=] (const MidiBinding& mb) { return mb.action == act && mb.deck == dk && mb.number == nm; });
        };
        const auto eqRow = std::find_if (p.bindings.begin(), p.bindings.end(), [] (const MidiBinding& mb) { return mb.action == "eq_high"; });
        rep.check (p.controller == "Test Board 4" && hasP ("play_pause", 0, 11) && hasP ("play_pause", 1, 11) && hasP ("jog", 0, 6)
                   && hasP ("jog_touch", 0, 6) && hasP ("pad_1", 0, 0x14) && hasP ("pad_2", 0, 0x15)
                   && eqRow != p.bindings.end() && eqRow->encoding == MidiBinding::Encoding::absolute14 && eqRow->lsbNumber == 0x30,
                   "Preset XML de un archivo: controles directos y por script (jog, pads en orden, EQ de 14 bits)");

        // The simulator plays every control of both through OpenMix.
        const auto dir = juce::File::createTempFile ("om-import");
        dir.createDirectory();
        dir.getChildFile ("Test Board 2.midi.csv").replaceWithText (csv);
        std::vector<MappingImport::Source> srcs { { "Test Board 2", dir.getChildFile ("Test Board 2.midi.csv"), {} } };
        const int simOk = simulateControllers (srcs, {});
        dir.deleteRecursively();
        rep.check (simOk == 0, "Simulación: cada control importado responde con la función, el deck y el valor correctos"_u);
    }

    if (usbRoot.isDirectory())
    {
        std::cout << "== Pendrive exportado (solo lectura)" << std::endl;

        // Snapshot every file (size + mtime) to prove nothing on the medium changes.
        auto fingerprint = [&usbRoot]
        {
            juce::StringArray fp;
            for (const auto& e : juce::RangedDirectoryIterator (usbRoot, true, "*", juce::File::findFilesAndDirectories))
                fp.add (e.getFile().getRelativePathFrom (usbRoot) + "|" + juce::String (e.getFileSize()) + "|"
                        + juce::String (e.getModificationTime().toMilliseconds()));
            fp.sort (false);
            return fp.joinIntoString ("\n");
        };
        const auto before = fingerprint();

        juce::String err;
        auto ex = UsbExport::load (usbRoot, err);
        rep.check (ex != nullptr, "export.pdb leído"_u, err);
        if (ex != nullptr)
        {
            rep.check (ex->tracks.size() == 2, "2 pistas", juce::String ((int) ex->tracks.size()));
            const auto* t1 = ex->track (1);
            rep.check (t1 != nullptr && t1->title == "Test Groove 124 (USB ñ)"_u, "Título UTF-16"_u, t1 ? t1->title : juce::String());
            rep.check (t1 != nullptr && t1->artist == "Test Artist" && t1->genre == "House", "Artista y género"_u, t1 ? t1->artist + " / " + t1->genre : juce::String());
            rep.check (t1 != nullptr && std::abs (t1->bpm - 124.0) < 0.01, "BPM del pendrive");
            rep.check (t1 != nullptr && UsbExport::keyToCamelot (t1->key) == "11B", "Tonalidad → Camelot"_u, t1 ? t1->key + " → "_u + UsbExport::keyToCamelot (t1->key) : juce::String());
            rep.check (t1 != nullptr && ex->fileFor (*t1).existsAsFile(), "Ruta del archivo en el pendrive");

            const UsbExport::PlaylistRow* warm = nullptr;
            bool folder = false;
            for (auto& p : ex->playlists) { if (p.name == "Warm up") warm = &p; if (p.name == "Sets" && p.isFolder) folder = true; }
            rep.check (folder && warm != nullptr && warm->parentId == 10, "Carpeta y playlist anidada");
            rep.check (warm != nullptr && warm->trackIds == std::vector<int> { 2, 1 }, "Orden de la playlist");

            if (t1 != nullptr)
            {
                const auto an = UsbExport::readAnalysis (*ex, *t1);
                rep.check (std::abs (an.grid.bpm - 124.0) < 0.01 && std::abs (an.grid.firstBeatSeconds - 0.25) < 0.002, "Beatgrid (PQTZ)",
                           juce::String (an.grid.bpm, 2) + " @ " + juce::String (an.grid.firstBeatSeconds, 3));
                rep.check (std::abs (an.hotCues[0] - 8.0) < 0.001 && std::abs (an.hotCues[2] - 32.0) < 0.001 && an.hotCues[1] < 0.0, "Hot cues (PCOB)");
                rep.check (std::abs (an.cuePoint - 4.0) < 0.001, "Memory cue", juce::String (an.cuePoint, 3));

                auto tr = decode (engine, ex->fileFor (*t1));
                auto& d3 = engine.deck (0);
                d3.setTrack (tr);
                d3.setPlaying (true);
                run (d3, 0.5);
                rep.check (d3.getPosition() > 0.4, "Reproduce desde el pendrive");
                d3.setTrack (nullptr);
            }
        }
        rep.check (before == fingerprint(), "Ningún archivo del pendrive cambió"_u);

        // Cues created in OpenMix travel with the drive in <drive>/OpenMix only.
        VolumeCueStore::setExtraVolumeRoot (usbRoot);
        usbRoot.getChildFile ("OpenMix").deleteRecursively();
        const auto exportBefore = [&usbRoot]
        {
            juce::StringArray fp;
            for (const auto& e : juce::RangedDirectoryIterator (usbRoot, true, "*", juce::File::findFilesAndDirectories))
                if (! e.getFile().getRelativePathFrom (usbRoot).startsWith ("OpenMix"))
                    fp.add (e.getFile().getRelativePathFrom (usbRoot) + "|" + juce::String (e.getFileSize()) + "|"
                            + juce::String (e.getModificationTime().toMilliseconds()));
            fp.sort (false);
            return fp.joinIntoString ("\n");
        };
        const auto fpBefore = exportBefore();
        VolumeCueStore store;
        const auto trackFile = usbRoot.getChildFile ("Contents/Test Artist - Test Groove 124.wav");
        rep.check (! store.get (trackFile).has_value() && ! usbRoot.getChildFile ("OpenMix").exists(),
                   "Leer no crea nada en el pendrive");
        VolumeCueStore::Cues c;
        c.hotCues[0] = 12.5; c.hotCues[4] = 60.0; c.cuePoint = 2.0; c.savedLoops[1] = { 10.0, 12.0 };
        const auto putErr = store.put (trackFile, c);
        rep.check (putErr.isEmpty() && VolumeCueStore::storeFile (usbRoot).existsAsFile(), "Cues guardadas en OpenMix/biblioteca.json", putErr);
        VolumeCueStore fresh;
        const auto back = fresh.get (trackFile);
        rep.check (back.has_value() && std::abs (back->hotCues[0] - 12.5) < 1e-9 && std::abs (back->hotCues[4] - 60.0) < 1e-9
                   && std::abs (back->cuePoint - 2.0) < 1e-9 && std::abs (back->savedLoops[1].second - 12.0) < 1e-9,
                   "Cues se recuperan desde el pendrive");
        rep.check (fpBefore == exportBefore(), "Fuera de la carpeta OpenMix no cambió nada"_u);
        usbRoot.getChildFile ("OpenMix").deleteRecursively();
        VolumeCueStore::setExtraVolumeRoot ({});
    }

    std::cout << std::endl << rep.passed << " OK, " << rep.failed << " fallas" << std::endl;
    return rep.failed == 0 ? 0 : 1;
}

//==============================================================================
/** Plays every control of a controller mapping through OpenMix as the real device would (the exact
    MIDI messages), and checks that each one reaches the right function, deck and value, that no
    message is claimed by two functions, and that the decks really react. */
int simulateControllers (const std::vector<MappingImport::Source>& sources, const juce::String& only)
{
    auto print = [] (const juce::String& s) { std::cout << s.toRawUTF8() << std::endl; };
    const auto previousData = Library::dataFolder();
    const auto scratch = juce::File::createTempFile ("om-sim");
    scratch.createDirectory();
    Library::setDataFolderOverride (scratch);                 // never touch the user's own mappings

    int controllers = 0, clean = 0;
    for (auto& src : sources)
    {
        if (only.isNotEmpty() && src.controller != only) continue;
        const auto conv = MappingImport::convert (src);
        ++controllers;
        if (conv.bindings.empty())
        {
            print (juce::String::fromUTF8 ("  FALLA ") + src.controller + juce::String::fromUTF8 ("  ·  no se pudo traducir ningún control"));
            continue;
        }

        AudioEngine eng;
        eng.prepareForTest (sr, block);
        auto ta = sineTrack (220.0, sr, 60.0, 0.3f); ta->setGrid ({ 124.0, 0.0 });
        auto tb = sineTrack (330.0, sr, 60.0, 0.3f); tb->setGrid ({ 128.0, 0.0 });
        eng.deck (0).setTrack (ta);
        eng.deck (1).setTrack (tb);
        std::vector<float> l (block), r (block);
        float* outs[2] = { l.data(), r.data() };
        auto runE = [&] (int n) { for (int i = 0; i < n; ++i) eng.audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, block, {}); };

        Actions actions (eng, {});
        MidiEngine midi (actions);
        std::vector<MidiBinding> map;
        for (auto b : conv.bindings) { b.device = "SIM"; map.push_back (b); }
        midi.setBindings (map);

        struct Hit { juce::String action; int deck; float value; };
        std::vector<Hit> hits;
        midi.onDispatch = [&hits] (const MidiBinding& b, int deck, float v) { hits.push_back ({ b.action, deck, v }); };

        const MidiBinding* shiftKey = nullptr;
        for (auto& b : map) if (b.action == "shift") { shiftKey = &b; break; }
        auto send = [&midi] (const juce::MidiMessage& m) { midi.inject ("SIM", m); };
        auto press = [&] (const MidiBinding& b, bool down)
        {
            const int v = down ? 127 : 0;
            if (b.kind == MidiBinding::Kind::note) send (down ? juce::MidiMessage::noteOn (b.channel, b.number, (juce::uint8) v) : juce::MidiMessage::noteOff (b.channel, b.number));
            else send (juce::MidiMessage::controllerEvent (b.channel, b.number, v));
        };

        juce::StringArray problems;
        int ok = 0, checked = 0;
        std::map<juce::String, juce::String> seenMessage;        // message (+layer) → action, for conflicts
        for (auto& b : map)
        {
            if (b.action == "shift" || b.outputOnly) continue;           // lights without a control: nothing to press
            ++checked;
            const auto* info = actions.find (b.action);
            const int expectDeck = b.action == "vdj" ? juce::jlimit (0, AudioEngine::numDecks - 1, b.deck)      // scripts run on their deck
                                 : info != nullptr && info->perDeck ? b.deck : -1;
            const auto key = juce::String ((int) b.kind) + ":" + juce::String (b.channel) + ":" + juce::String (b.number) + (b.shift ? ":S" : "");
            if (auto it = seenMessage.find (key); it != seenMessage.end() && it->second != b.action)
                problems.add (juce::String::fromUTF8 ("conflicto: ") + b.describeControl() + " → " + it->second + " y " + b.action);
            seenMessage[key] = b.action;

            if (b.shift)
            {
                if (shiftKey == nullptr) { problems.add (b.action + " necesita SHIFT y no hay botón SHIFT"); continue; }
                press (*shiftKey, true);
            }

            hits.clear();
            float target = -1.0f;
            switch (b.encoding)
            {
                case MidiBinding::Encoding::button:
                    press (b, true);
                    break;
                case MidiBinding::Encoding::absolute7:
                case MidiBinding::Encoding::absolute14:
                {
                    // Catch the control first (soft takeover), then move it to a known place.
                    const float cur = actions.currentValue (b.action, expectDeck);
                    auto move = [&] (float v)
                    {
                        if (b.kind == MidiBinding::Kind::pitchWheel) { send (juce::MidiMessage::pitchWheel (b.channel, juce::jlimit (0, 16383, (int) std::round (v * 16383.0f)))); return; }
                        const int v14 = juce::jlimit (0, 16383, (int) std::round (v * 16383.0f));
                        send (juce::MidiMessage::controllerEvent (b.channel, b.number, b.encoding == MidiBinding::Encoding::absolute14 ? v14 >> 7 : juce::jlimit (0, 127, (int) std::round (v * 127.0f))));
                        if (b.encoding == MidiBinding::Encoding::absolute14) send (juce::MidiMessage::controllerEvent (b.channel, b.lsbNumber, v14 & 127));
                    };
                    if (cur >= 0.0f) move (cur);
                    target = cur >= 0.5f ? 0.2f : 0.8f;
                    hits.clear();
                    move (target);
                    break;
                }
                case MidiBinding::Encoding::relativeOffset: send (juce::MidiMessage::controllerEvent (b.channel, b.number, 65)); break;
                case MidiBinding::Encoding::relativeTwos:   send (juce::MidiMessage::controllerEvent (b.channel, b.number, 1)); break;
                case MidiBinding::Encoding::relativeSign:   send (juce::MidiMessage::controllerEvent (b.channel, b.number, 1)); break;
            }

            bool reached = false;
            for (auto& h : hits)
                if (h.action == b.action && h.deck == expectDeck
                    && (target < 0.0f || std::abs (h.value - (b.invert ? 1.0f - target : target)) < 0.02f))
                    reached = true;
            if (reached) ++ok;
            else problems.add (b.action + " (deck " + juce::String (expectDeck + 1) + ") no respondió a " + b.describeControl());

            if (b.encoding == MidiBinding::Encoding::button) press (b, false);
            if (b.shift && shiftKey != nullptr) press (*shiftKey, false);
        }

        // The decks really react: PLAY, volume, EQ, pitch, hot cue, jog — on both decks.
        juce::StringArray effects;
        for (int d = 0; d < 2; ++d)
        {
            auto find = [&map, d] (const char* action) -> const MidiBinding*
            {
                for (auto& b : map) if (b.action == action && b.deck == d && ! b.shift && ! b.outputOnly) return &b;
                return nullptr;
            };
            auto& deck = eng.deck (d);
            if (auto* p = find ("play_pause"))
            {
                deck.setPlaying (false);
                press (*p, true); press (*p, false); runE (4);
                if (! deck.isPlaying()) effects.add ("PLAY no arranca el deck " + juce::String (d + 1));
                press (*p, true); press (*p, false); runE (2);
            }
            if (auto* hc = find ("hot_cue_1"))
            {
                deck.setPlaying (false);
                deck.seek (10.0); runE (2);
                press (*hc, true); press (*hc, false); runE (2);
                if (deck.getHotCue (0) < 0.0) effects.add ("el pad 1 no guarda el hot cue en el deck " + juce::String (d + 1));
            }
            if (find ("volume") != nullptr)
                if (std::abs (eng.channel (d).fader.load() - actions.currentValue ("volume", d)) > 0.01f || actions.currentValue ("volume", d) < 0.0f)
                    effects.add ("el fader de volumen no movió el canal " + juce::String (d + 1));
            if (auto* j = find ("jog"))
            {
                deck.setPlaying (false);
                runE (2);
                const double before = deck.getPosition();
                for (int i = 0; i < 64; ++i)
                    send (juce::MidiMessage::controllerEvent (j->channel, j->number, j->encoding == MidiBinding::Encoding::relativeOffset ? 65 : 1));
                runE (2);
                if (std::abs (deck.getPosition() - before) < 0.01) effects.add ("el jog no mueve el deck " + juce::String (d + 1));
            }
        }
        problems.addArray (effects);

        // Core functions a two-deck controller is expected to drive.
        juce::StringArray missing;
        for (auto* core : { "play_pause", "cue_button", "sync", "jog", "pitch", "volume", "eq_high", "eq_mid", "eq_low", "hot_cue_1", "load", "crossfader" })
            for (int d = 0; d < 2; ++d)
            {
                const bool perDeck = actions.find (core) != nullptr && actions.find (core)->perDeck;
                if (! perDeck && d == 1) continue;
                const juce::String alt = juce::String (core) == "hot_cue_1" ? "pad_1" : juce::String();   // pads start on the hot cue page
                if (std::none_of (map.begin(), map.end(), [&] (const MidiBinding& mb) { return (mb.action == core || (alt.isNotEmpty() && mb.action == alt)) && (! perDeck || mb.deck == d); }))
                    missing.add (juce::String (core) + (perDeck ? " (deck " + juce::String (d + 1) + ")" : juce::String()));
            }

        const bool allGood = problems.isEmpty();
        if (allGood) ++clean;
        print ((allGood ? "  OK    " : "  FALLA ") + src.controller + "  ·  " + juce::String (ok) + "/" + juce::String (checked)
               + juce::String::fromUTF8 (" controles responden · ") + juce::String (conv.untranslated.size())
               + juce::String::fromUTF8 (" funciones sin equivalente")
               + (missing.isEmpty() ? juce::String::fromUTF8 (" · funciones básicas completas") : juce::String::fromUTF8 (" · faltan: ") + missing.joinIntoString (", ")));
        for (int i = 0; i < juce::jmin (problems.size(), 12); ++i)
            print ("          - " + problems[i]);
        if (problems.size() > 12) print ("          … y " + juce::String (problems.size() - 12) + " más");
    }
    print ("\n" + juce::String (clean) + " de " + juce::String (controllers) + juce::String::fromUTF8 (" controladores sin fallas"));
    scratch.deleteRecursively();
    Library::setDataFolderOverride (previousData);
    return clean == controllers && controllers > 0 ? 0 : 1;
}

//==============================================================================
/** Intensive simulation of every mapping that ships inside OpenMix, with the pads and lights wired
    as in the app (one DeckView per deck): every control on its layer, SHIFT isolation, the decks
    really reacting on every deck the controller drives, lights that turn on and off (also when a hot
    cue is deleted with SHIFT held), no light flicker, every light off at exit, plus jog and pitch
    measurements compared across controllers. */
int simulateLibrary (const juce::String& only)
{
    auto print = [] (const juce::String& s) { std::cout << s.toRawUTF8() << std::endl; };
    const auto previousData = Library::dataFolder();
    const auto scratch = juce::File::createTempFile ("om-simlib");
    scratch.createDirectory();
    Library::setDataFolderOverride (scratch);

    struct Measure { juce::String name; double jog = 0.0; int pitchSign = 0; };
    std::vector<Measure> measures;
    std::map<juce::String, int> categories;
    int controllers = 0, clean = 0, bindingsTotal = 0, fourDeck = 0;

    for (auto& [name, bundled] : ControllerLibrary::allBundled())
    {
        if (only.isNotEmpty() && ! name.containsIgnoreCase (only)) continue;
        ++controllers;
        juce::StringArray problems;
        auto problem = [&problems, &categories] (const juce::String& category, const juce::String& text)
        {
            ++categories[category];
            problems.add (text);
        };

        AudioEngine eng;
        eng.prepareForTest (sr, block);
        for (int d = 0; d < AudioEngine::numDecks; ++d)
        {
            auto t = sineTrack (220.0 + 55.0 * d, sr, 60.0, 0.3f);
            t->setGrid ({ 124.0 + d, 0.0 });
            eng.deck (d).setTrack (t);
        }
        std::vector<float> l (block), r (block);
        float* outs[2] = { l.data(), r.data() };
        auto runE = [&] (int n) { for (int i = 0; i < n; ++i) eng.audioDeviceIOCallbackWithContext (nullptr, 0, outs, 2, block, {}); };

        std::array<std::unique_ptr<DeckView>, AudioEngine::numDecks> views;
        for (int d = 0; d < AudioEngine::numDecks; ++d) views[(size_t) d] = std::make_unique<DeckView> (eng, d);
        auto view = [&views] (int d) -> DeckView& { return *views[(size_t) juce::jlimit (0, AudioEngine::numDecks - 1, d)]; };
        Actions::Hooks hooks;
        hooks.padPress = [&view] (int d, int pad, float v, bool shifted) { view (d).externalPad (pad, v, shifted); };
        hooks.padPage = [&view] (int d) { view (d).nextPadPage(); };
        hooks.padLed = [&view] (int d, int pad) { return view (d).padLed (pad); };
        hooks.padMode = [&view] (int d, int page, const juce::String&) { if (page >= 0) view (d).showPadPage (page); };
        hooks.isPadPage = [&view] (int d, int page) { return view (d).isPadPage (page); };
        hooks.padColour = [&view] (int d, int pad) { return view (d).padColour (pad, view (d).padLed (pad)); };
        Actions actions (eng, std::move (hooks));
        MidiEngine midi (actions);
        std::vector<MidiBinding> map;
        for (auto b : bundled) { b.device = "SIM"; map.push_back (b); }
        bindingsTotal += (int) map.size();
        midi.setBindings (map);

        struct Hit { juce::String action; int deck; float value; };
        std::vector<Hit> hits;
        midi.onDispatch = [&hits] (const MidiBinding& b, int deck, float v) { hits.push_back ({ b.action, deck, v }); };

        // Lights: last value sent per light, and how many messages went out.
        auto lightKey = [] (int channel, bool cc, int number) { return juce::String (channel) + (cc ? "c" : "n") + juce::String (number); };
        std::map<juce::String, int> lit;
        int lightMessages = 0;
        midi.onOutput = [&] (const juce::String&, const juce::MidiMessage& m)
        {
            const auto* raw = m.getRawData();
            const int type = raw[0] & 0xF0;
            if (type != 0x90 && type != 0xB0 && type != 0x80) return;
            lit[lightKey ((raw[0] & 0x0F) + 1, type == 0xB0, raw[1])] = type == 0x80 ? 0 : raw[2];
            ++lightMessages;
        };
        auto keyOf = [&lightKey] (const MidiBinding& b) { return lightKey (b.lightChannel(), b.lightKind() == MidiBinding::Kind::cc, b.lightNumber()); };
        auto valueOf = [&] (const MidiBinding& b) { auto it = lit.find (keyOf (b)); return it == lit.end() ? -1 : it->second; };

        const MidiBinding* shiftKey = nullptr;
        for (auto& b : map) if (b.action == "shift") { shiftKey = &b; break; }
        auto send = [&midi] (const juce::MidiMessage& m) { midi.inject ("SIM", m); };
        auto press = [&] (const MidiBinding& b, bool down)
        {
            if (b.kind == MidiBinding::Kind::note) send (down ? juce::MidiMessage::noteOn (b.channel, b.number, (juce::uint8) 127) : juce::MidiMessage::noteOff (b.channel, b.number));
            else send (juce::MidiMessage::controllerEvent (b.channel, b.number, down ? 127 : 0));
        };
        auto shift = [&] (bool down) { if (shiftKey != nullptr) press (*shiftKey, down); };
        auto expectDeckOf = [&actions] (const MidiBinding& b)
        {
            const auto* info = actions.find (b.action);
            return b.action == "vdj" ? juce::jlimit (0, AudioEngine::numDecks - 1, b.deck)
                 : info != nullptr && info->perDeck ? b.deck : -1;
        };
        auto sameMessage = [] (const MidiBinding& a, const MidiBinding& b)
        {
            return a.kind == b.kind && a.channel == b.channel && a.number == b.number;
        };
        // Moves an absolute control to `v` (0…1) after catching it where OpenMix has it (soft takeover).
        auto move = [&] (const MidiBinding& b, float v)
        {
            if (b.kind == MidiBinding::Kind::pitchWheel) { send (juce::MidiMessage::pitchWheel (b.channel, juce::jlimit (0, 16383, (int) std::round (v * 16383.0f)))); return; }
            const int v14 = juce::jlimit (0, 16383, (int) std::round (v * 16383.0f));
            send (juce::MidiMessage::controllerEvent (b.channel, b.number, b.encoding == MidiBinding::Encoding::absolute14 ? v14 >> 7 : juce::jlimit (0, 127, (int) std::round (v * 127.0f))));
            if (b.encoding == MidiBinding::Encoding::absolute14) send (juce::MidiMessage::controllerEvent (b.channel, b.lsbNumber, v14 & 127));
        };
        auto glide = [&] (const MidiBinding& b, float from, float to)
        {
            for (int i = 0; i <= 20; ++i) move (b, from + (to - from) * (float) i / 20.0f);
        };

        // 1 · Every control answers with its function, on its deck and its layer.
        std::map<juce::String, juce::String> seenMessage;
        int ok = 0, checked = 0;
        for (auto& b : map)
        {
            if (b.action == "shift" || b.outputOnly) continue;
            ++checked;
            const int expectDeck = expectDeckOf (b);
            const auto key = juce::String ((int) b.kind) + ":" + juce::String (b.channel) + ":" + juce::String (b.number) + (b.shift ? ":S" : "");
            if (auto it = seenMessage.find (key); it != seenMessage.end() && it->second != b.action)
                problem ("conflicto", juce::String::fromUTF8 ("conflicto: ") + b.describeControl() + " → " + it->second + " y " + b.action);
            seenMessage[key] = b.action;

            if (b.shift && shiftKey == nullptr) { problem ("sin SHIFT", b.action + " necesita SHIFT y no hay SHIFT"); continue; }
            if (b.shift) shift (true);
            hits.clear();
            float target = -1.0f;
            switch (b.encoding)
            {
                case MidiBinding::Encoding::button: press (b, true); break;
                case MidiBinding::Encoding::absolute7:
                case MidiBinding::Encoding::absolute14:
                {
                    const float cur = actions.currentValue (b.action, expectDeck);
                    if (cur >= 0.0f) move (b, cur);
                    target = cur >= 0.5f ? 0.2f : 0.8f;
                    hits.clear();
                    move (b, target);
                    break;
                }
                case MidiBinding::Encoding::relativeOffset: send (juce::MidiMessage::controllerEvent (b.channel, b.number, 65)); break;
                case MidiBinding::Encoding::relativeTwos:
                case MidiBinding::Encoding::relativeSign:   send (juce::MidiMessage::controllerEvent (b.channel, b.number, 1)); break;
            }
            bool reached = false;
            for (auto& h : hits)
                if (h.action == b.action && h.deck == expectDeck
                    && (target < 0.0f || std::abs (h.value - (b.invert ? 1.0f - target : target)) < 0.02f))
                    reached = true;
            if (reached) ++ok;
            else problem ("no responde", b.action + " (deck " + juce::String (expectDeck + 1) + ") no responde a " + b.describeControl());
            if (b.encoding == MidiBinding::Encoding::button) press (b, false);
            if (b.shift) shift (false);
        }

        // 2 · SHIFT isolation: a shifted function never fires without SHIFT, and a button with its own
        // SHIFT function does not also fire its normal one while SHIFT is held.
        if (shiftKey != nullptr)
            for (auto& b : map)
            {
                if (b.encoding != MidiBinding::Encoding::button || b.action == "shift" || b.outputOnly || ! b.shift) continue;
                const bool normalTwin = std::any_of (map.begin(), map.end(), [&] (const MidiBinding& o) { return ! o.shift && sameMessage (o, b) && o.action == b.action; });
                hits.clear();
                press (b, true); press (b, false);
                if (! normalTwin && std::any_of (hits.begin(), hits.end(), [&] (const Hit& h) { return h.action == b.action; }))
                    problem ("SHIFT", "SHIFT: " + b.action + juce::String::fromUTF8 (" se dispara sin SHIFT en ") + b.describeControl());
                for (auto& o : map)
                {
                    if (o.shift || o.outputOnly || ! sameMessage (o, b) || o.action == b.action || o.encoding != MidiBinding::Encoding::button) continue;
                    hits.clear();
                    shift (true); press (o, true); press (o, false); shift (false);
                    if (std::any_of (hits.begin(), hits.end(), [&] (const Hit& h) { return h.action == o.action; }))
                        problem ("SHIFT", "SHIFT: con SHIFT, " + b.describeControl() + juce::String::fromUTF8 (" también dispara ") + o.action);
                }
            }

        // The decks this controller drives.
        std::set<int> decks;
        for (auto& b : map)
            if (! b.outputOnly && expectDeckOf (b) >= 0) decks.insert (expectDeckOf (b));
        if (decks.size() >= 3) ++fourDeck;

        auto find = [&map] (std::initializer_list<const char*> ids, int d, bool shifted) -> const MidiBinding*
        {
            for (auto* id : ids)
                for (auto& b : map) if (b.action == id && b.deck == d && b.shift == shifted && ! b.outputOnly) return &b;
            return nullptr;
        };
        auto lightFor = [&map] (std::initializer_list<const char*> ids, int d) -> const MidiBinding*
        {
            for (auto* id : ids)
                for (auto& b : map) if (b.action == id && b.deck == d && ! b.shift && b.ledOut) return &b;
            return nullptr;
        };
        for (auto& b : map) if (b.action == "shift") press (b, false);
        for (int d = 0; d < AudioEngine::numDecks; ++d) { eng.deck (d).setPlaying (false); view (d).showPadPage (0); }
        runE (2);
        midi.tick();

        // 3 · The decks really react, and their lights follow.
        double jogSum = 0.0; int jogCount = 0;
        int pitchUp = 0, pitchDown = 0;
        for (int d : decks)
        {
            auto& deck = eng.deck (d);
            const auto tag = " (deck " + juce::String (d + 1) + ")";
            if (auto* p = find ({ "play_pause", "play" }, d, false))
            {
                deck.setPlaying (false); runE (1);
                press (*p, true); press (*p, false); runE (4);
                if (! deck.isPlaying()) problem ("decks", "PLAY no arranca" + tag);
                midi.tick();
                if (auto* led = lightFor ({ "play_pause", "play" }, d))
                    if (deck.isPlaying() && valueOf (*led) == led->offValue) problem ("luces", "la luz de PLAY no se prende" + tag);
                press (*p, true); press (*p, false); runE (2);
                deck.setPlaying (false); runE (1);
                midi.tick();
                // Paused with a track it blinks (as on screen); without a track it must be off.
                deck.setTrack (nullptr); runE (1);
                midi.tick();
                if (auto* led = lightFor ({ "play_pause", "play" }, d))
                    if (valueOf (*led) != led->offValue) problem ("luces", "la luz de PLAY no se apaga" + tag);
                auto t = sineTrack (220.0 + 55.0 * d, sr, 60.0, 0.3f);
                t->setGrid ({ 124.0 + d, 0.0 });
                deck.setTrack (t); runE (1);
            }

            // Hot cue 1: set with the pad, light on; deleted from the screen, light off; set again and
            // deleted with SHIFT (+ pad, or the unit's own SHIFT notes), light off after SHIFT.
            view (d).showPadPage (0);
            const auto* pad = find ({ "hot_cue_1", "pad_1" }, d, false);
            const auto* padLight = lightFor ({ "pad_1", "hot_cue_1" }, d);
            if (pad != nullptr)
            {
                deck.clearHotCue (0);
                deck.seek (10.0); runE (2);
                press (*pad, true); press (*pad, false); runE (2);
                if (deck.getHotCue (0) < 0.0) problem ("decks", "el pad 1 no guarda el hot cue" + tag);
                midi.tick();
                if (padLight != nullptr && deck.getHotCue (0) >= 0.0 && valueOf (*padLight) == padLight->offValue)
                    problem ("luces", "la luz del hot cue no se prende" + tag);
                deck.clearHotCue (0);
                midi.tick();
                if (padLight != nullptr && valueOf (*padLight) != padLight->offValue)
                    problem ("luces", "la luz del hot cue no se apaga al borrarlo desde la pantalla" + tag);

                // With SHIFT: the unit's own delete message, or SHIFT + the same pad.
                const MidiBinding* del = find ({ "pad_shift_1", "delete_hot_cue_1" }, d, false);
                if (del == nullptr) del = find ({ "pad_1", "hot_cue_1", "delete_hot_cue_1", "pad_shift_1" }, d, true);
                if (del != nullptr && shiftKey != nullptr)
                {
                    press (*pad, true); press (*pad, false); runE (2);
                    midi.tick();
                    shift (true);
                    midi.tick();
                    press (*del, true); press (*del, false); runE (2);
                    midi.tick();
                    shift (false);
                    midi.tick();
                    if (deck.getHotCue (0) >= 0.0) problem ("decks", "SHIFT + pad 1 no borra el hot cue" + tag);
                    else if (padLight != nullptr && valueOf (*padLight) != padLight->offValue)
                        problem ("luces", "la luz del hot cue no se apaga al borrarlo con SHIFT" + tag);
                    deck.clearHotCue (0);
                }
            }

            // Jog: how far 100 steps move a stopped deck (compared across controllers below).
            if (auto* j = find ({ "jog" }, d, false))
            {
                deck.setPlaying (false); deck.seek (20.0); runE (2);
                const double before = deck.getPosition();
                for (int i = 0; i < 100; ++i)
                    send (juce::MidiMessage::controllerEvent (j->channel, j->number,
                          j->encoding == MidiBinding::Encoding::relativeOffset ? 65
                        : j->encoding == MidiBinding::Encoding::absolute7 ? (i % 2 ? 66 : 64) : 1));
                runE (4);
                const double moved = deck.getPosition() - before;
                if (std::abs (moved) < 0.001) problem ("decks", "el jog no mueve el deck" + tag);
                else if (moved < 0.0) problem ("decks", "el jog mueve al revés" + tag);
                else { jogSum += moved / 100.0; ++jogCount; }
            }

            // Pitch: the fader end that sends low values (top on most units) is −, the other +.
            if (auto* p = find ({ "pitch" }, d, false))
                if (p->encoding == MidiBinding::Encoding::absolute7 || p->encoding == MidiBinding::Encoding::absolute14)
                {
                    const float cur = actions.currentValue ("pitch", d);
                    glide (*p, cur >= 0.0f ? cur : 0.5f, 0.05f); runE (2);
                    const double low = deck.getTempoRatio();
                    glide (*p, 0.05f, 0.95f); runE (2);
                    const double high = deck.getTempoRatio();
                    if (std::abs (high - low) < 1e-4) problem ("decks", "el pitch no cambia el tempo" + tag);
                    else (low < high ? pitchUp : pitchDown)++;
                    glide (*p, 0.95f, 0.5f);
                }

            if (auto* v = find ({ "volume" }, d, false))
            {
                const float cur = actions.currentValue ("volume", d);
                glide (*v, cur >= 0.0f ? cur : 0.5f, 0.1f);
                const float a = eng.channel (d).fader.load();
                glide (*v, 0.1f, 0.9f);
                if (std::abs (eng.channel (d).fader.load() - a) < 0.3f) problem ("decks", "el fader de volumen no mueve el canal" + tag);
            }
        }

        // 4 · No flicker: with nothing changing, a second frame sends no light (meters and blinking excluded).
        for (int d = 0; d < AudioEngine::numDecks; ++d) eng.deck (d).setPlaying (false);
        runE (2);
        midi.tick();
        std::set<juce::String> moving;
        for (auto& b : map)
            if (b.ledOut && (Actions::isMeter (b.action) || (b.action != "vdj" && actions.ledLevel (b.action, juce::jmax (0, b.deck)) == Actions::Led::blink)
                             || b.action == "vdj"))
                moving.insert (keyOf (b));
        auto before = lit;
        lightMessages = 0;
        midi.tick();
        int flicker = 0;
        for (auto& [k, v] : lit)
            if (! moving.contains (k) && (! before.contains (k) || before[k] != v)) ++flicker;
        if (flicker > 0) problem ("luces", juce::String (flicker) + juce::String::fromUTF8 (" luces cambian sin que cambie nada (parpadeo)"));

        // 5 · Closing OpenMix switches every light off.
        midi.allLightsOff();
        std::map<juce::String, int> offOf;
        for (auto& b : map) if (b.ledOut) offOf.emplace (keyOf (b), b.offValue);
        int stillOn = 0;
        for (auto& [k, v] : lit)
            if (auto it = offOf.find (k); it != offOf.end() && v != it->second) ++stillOn;
        if (stillOn > 0) problem ("luces", juce::String (stillOn) + juce::String::fromUTF8 (" luces quedan prendidas al cerrar"));

        measures.push_back ({ name, jogCount > 0 ? jogSum / jogCount : 0.0, pitchUp > 0 ? 1 : pitchDown > 0 ? -1 : 0 });

        const bool allGood = problems.isEmpty();
        if (allGood) ++clean;
        print ((allGood ? "  OK    " : "  FALLA ") + name + "  ·  " + juce::String (ok) + "/" + juce::String (checked)
               + juce::String::fromUTF8 (" controles · decks ") + juce::String ((int) decks.size()));
        for (int i = 0; i < juce::jmin (problems.size(), 15); ++i)
            print ("          - " + problems[i]);
        if (problems.size() > 15) print (juce::String::fromUTF8 ("          … y ") + juce::String (problems.size() - 15) + juce::String::fromUTF8 (" más"));
    }

    // Jog: one turn of a real platter moves about 1,8 s (33⅓ rpm). Steps per turn differ, so the
    // distance per step is only compared: far from the others means a mapping to check by hand.
    std::vector<double> jogs;
    for (auto& m : measures) if (m.jog > 0.0) jogs.push_back (m.jog);
    std::sort (jogs.begin(), jogs.end());
    if (! jogs.empty())
    {
        const double median = jogs[jogs.size() / 2];
        print (juce::String::fromUTF8 ("\nJog: mediana ") + juce::String (median * 1000.0, 2) + juce::String::fromUTF8 (" ms por paso. Muy lejos de la mediana (revisar a mano):"));
        for (auto& m : measures)
            if (m.jog > 0.0 && (m.jog > median * 4.0 || m.jog < median / 4.0))
                print ("  " + m.name + ": " + juce::String (m.jog * 1000.0, 2) + " ms por paso");
    }
    int up = 0, down = 0;
    for (auto& m : measures) (m.pitchSign > 0 ? up : m.pitchSign < 0 ? down : up) += m.pitchSign != 0 ? 1 : 0;
    print (juce::String::fromUTF8 ("\nPitch: ") + juce::String (up) + juce::String::fromUTF8 (" con valores bajos = − (lo habitual: arriba −), ") + juce::String (down) + " al revés:");
    for (auto& m : measures) if (m.pitchSign < 0) print ("  " + m.name);

    print ("\nProblemas por tipo:");
    for (auto& [c, n] : categories) print ("  " + c + ": " + juce::String (n));
    print ("\n" + juce::String (clean) + " de " + juce::String (controllers) + juce::String::fromUTF8 (" controladores sin fallas · ")
           + juce::String (bindingsTotal) + " asignaciones · " + juce::String (fourDeck) + " de 4 decks");
    scratch.deleteRecursively();
    Library::setDataFolderOverride (previousData);
    return clean == controllers && controllers > 0 ? 0 : 1;
}

//==============================================================================
/** Builds the mapping library that ships inside OpenMix: every source that passes the full
    simulation is converted, given the MIDI names its controller may announce, and written to one
    JSON file (Resources/mappings/library.json). */
int buildMappingLibrary (const juce::File& sourceFolder, const juce::File& outFile)
{
    juce::Array<juce::var> entries;
    juce::StringArray notices;
    std::vector<juce::File> files;
    for (const auto& e : juce::RangedDirectoryIterator (sourceFolder, false, "*.xml;*.csv;*.json", juce::File::findFiles))
        files.push_back (e.getFile());
    std::sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b) { return a.getFileName().compareNatural (b.getFileName()) < 0; });

    // OpenMix's own mappings ("<model>.openmix.json": written and checked by hand, every function of
    // the controller) take the place of any mapping converted from another program for that model.
    std::set<juce::String> native;
    for (auto& f : files)
    {
        if (! f.getFileName().endsWithIgnoreCase (".openmix.json")) continue;
        auto v = juce::JSON::parse (f);
        const auto name = v["name"].toString();
        if (name.isEmpty() || v["bindings"].getArray() == nullptr) { std::cout << "  descartado: " << f.getFileName().toRawUTF8() << std::endl; continue; }
        auto o = std::make_unique<juce::DynamicObject>();
        o->setProperty ("id", ControllerLibrary::normalise (name));
        o->setProperty ("name", name);
        o->setProperty ("author", v["author"]);
        o->setProperty ("match", v["match"]);
        o->setProperty ("bindings", v["bindings"]);
        if ((bool) v["hardwareMixer"]) o->setProperty ("hardwareMixer", true);
        if ((bool) v["soundcard"]) o->setProperty ("soundcard", true);
        if (v["vdj"].isObject()) o->setProperty ("vdj", v["vdj"]);
        if (v["state_request"].isArray()) o->setProperty ("state_request", v["state_request"]);   // "where are your knobs?" on connect
        native.insert (ControllerLibrary::normalise (name));
        entries.add (juce::var (o.release()));
        notices.add ("- " + name + (v["author"].toString().isNotEmpty() ? juce::String::fromUTF8 (" — ") + v["author"].toString() : juce::String()));
        std::cout << "  incluido (propio): " << name.toRawUTF8() << " (" << v["bindings"].size() << " asignaciones)" << std::endl;
    }

    for (auto& f : files)
    {
        if (f.hasFileExtension (".json")) continue;
        MappingImport::Source src { f.getFileNameWithoutExtension(), f, f };
        auto r = MappingImport::convert (src);
        const bool twoDecks = std::count_if (r.bindings.begin(), r.bindings.end(), [] (const MidiBinding& b) { return b.action == "play_pause" && ! b.outputOnly; }) >= 2;
        if (r.bindings.size() < 20 || ! twoDecks || simulateControllers ({ src }, {}) != 0)
        {
            std::cout << "  descartado: " << f.getFileName().toRawUTF8() << std::endl;
            continue;
        }

        // Names to recognise it by: the full model name and its tail ("Brand Model X" → "Model X"),
        // for every variant the title covers ("Mix 2/4" → "Mix 2", "Mix 4"; "(Pro) 3" with and without
        // "Pro"; version tags dropped).
        auto name = r.controller.isNotEmpty() ? r.controller : src.controller;
        auto words = juce::StringArray::fromTokens (name, " ", "");
        words.removeEmptyStrings();
        for (int i = words.size(); --i >= 0;)
            if (words[i].startsWithIgnoreCase ("v") && words[i].containsChar ('.') && words[i].substring (1).containsOnly ("0123456789."))
                words.remove (i);                                   // "v0.995"
        name = words.joinIntoString (" ");
        std::vector<juce::StringArray> variants { {} };
        for (auto& w : words)
        {
            std::vector<juce::StringArray> next;
            juce::StringArray options;
            if (w.startsWithChar ('(') && w.endsWithChar (')')) options = juce::StringArray (w.substring (1, w.length() - 1), juce::String());
            else if (w.containsChar ('/'))                      options = juce::StringArray::fromTokens (w, "/", "");
            else                                                options = { w };
            for (auto& v : variants)
                for (auto& o : options) { auto c = v; if (o.isNotEmpty()) c.add (o); next.push_back (c); }
            variants = next;
        }
        juce::Array<juce::var> match;
        for (auto& v : variants)
            for (int i = 0; i < v.size(); ++i)
            {
                juce::StringArray tail;
                for (int j = i; j < v.size(); ++j) tail.add (v[j]);
                const auto pattern = tail.joinIntoString (" ");
                const bool specific = i == 0 || tail.size() >= 2 || pattern.containsAnyOf ("0123456789-");   // the full name always; not just "Platinum"
                if (specific && ControllerLibrary::normalise (pattern).length() >= 5 && ! match.contains (pattern))
                    match.add (pattern);
            }

        if (native.count (ControllerLibrary::normalise (name)) > 0)
        {
            std::cout << "  reemplazado por el mapeo propio: " << f.getFileName().toRawUTF8() << std::endl;
            continue;
        }

        juce::String author;
        if (auto xml = juce::XmlDocument::parse (f))
            if (auto* info = xml->getChildByName ("info"))
                author = info->getChildElementAllSubText ("author", {}).trim();

        juce::Array<juce::var> bindings;
        for (auto b : r.bindings) { b.device = "*"; bindings.add (b.toVar()); }
        auto o = std::make_unique<juce::DynamicObject>();
        o->setProperty ("id", ControllerLibrary::normalise (name));
        o->setProperty ("name", name);
        o->setProperty ("author", author);
        auto m = std::make_unique<juce::DynamicObject>();
        m->setProperty ("midi", match);
        o->setProperty ("match", juce::var (m.release()));
        o->setProperty ("bindings", bindings);
        // Vendor tables without channel faders or EQ over MIDI: the unit mixes the decks itself, so each
        // deck needs its own output. (Community mappings may just leave a control out; not flagged.)
        auto has = [&r] (const char* a) { return std::any_of (r.bindings.begin(), r.bindings.end(), [a] (const MidiBinding& b) { return b.action == a && ! b.outputOnly; }); };
        if (f.hasFileExtension (".csv") && (! has ("volume") || ! has ("eq_high")))
            o->setProperty ("hardwareMixer", true);
        entries.add (juce::var (o.release()));
        notices.add ("- " + name + (author.isNotEmpty() ? juce::String::fromUTF8 (" — ") + author : juce::String()));
        std::cout << "  incluido: " << name.toRawUTF8() << " (" << bindings.size() << " asignaciones)" << std::endl;
    }

    auto root = std::make_unique<juce::DynamicObject>();
    root->setProperty ("version", 1);
    root->setProperty ("mappings", entries);
    outFile.getParentDirectory().createDirectory();
    outFile.replaceWithText (juce::JSON::toString (juce::var (root.release()), juce::JSON::FormatOptions{}.withSpacing (juce::JSON::Spacing::none)));
    outFile.getSiblingFile ("CREDITS.txt").replaceWithText (notices.joinIntoString ("\n") + "\n", false, false, "\n");
    std::cout << entries.size() << " mapeos en la biblioteca incluida" << std::endl;
    return entries.isEmpty() ? 1 : 0;
}

} // namespace om

namespace om
{
int intentCheck (const juce::File& phrases)
{
    AudioEngine eng;
    Actions actions (eng, {});
    MapAssistant assistant (actions);

    if (! phrases.existsAsFile())
    {
        for (auto& a : actions.list())
            std::cout << (a.id + "|" + a.label + "|" + a.category + "|" + juce::String ((int) a.type) + "|" + (a.perDeck ? "deck" : "global")).toRawUTF8() << std::endl;
        return 0;
    }

    int ok = 0, total = 0;
    for (auto line : juce::StringArray::fromLines (phrases.loadFileAsString()))
    {
        auto f = juce::StringArray::fromTokens (line, "\t", "");
        if (line.trim().isEmpty() || line.startsWithChar ('#') || f.size() < 2) continue;
        ++total;
        const auto r = assistant.interpret (f[0], 3);
        const auto& best = r.empty() ? MapAssistant::Reading() : r.front();
        const int wantDeck = f.size() > 2 && f[2].isNotEmpty() ? f[2].getIntValue() : -3;
        const bool wantShift = f.size() > 3 && f[3] == "S";
        const bool good = best.action == f[1] && (wantDeck == -3 || best.deck == wantDeck) && best.shift == wantShift;
        if (good) ++ok;
        else
            std::cout << ("MAL  " + f[0] + "  →  " + best.action + " d" + juce::String (best.deck) + (best.shift ? " S" : "")
                          + "   (esperado " + f[1] + (wantDeck != -3 ? " d" + juce::String (wantDeck) : juce::String()) + (wantShift ? " S" : "") + ")"
                          + (r.size() > 1 ? "   2º " + r[1].action : juce::String())
                          + "   [" + juce::String (best.score, 2) + (r.size() > 1 ? " / " + juce::String (r[1].score, 2) : juce::String()) + "]").toRawUTF8() << std::endl;
    }
    std::cout << ok << " / " << total << " bien" << std::endl;
    return ok == total ? 0 : 1;
}
} // namespace om
