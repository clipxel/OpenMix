#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
namespace juce { class AudioFormatReader; }
#include <vector>
#include <memory>
#include <cmath>
#include <algorithm>
#include <utility>

namespace om
{

/** 3-band peak envelope used by every waveform view.
    One frame per (1 / framesPerSecond) seconds; values 0..255. */
struct WaveformData
{
    static constexpr double framesPerSecond = 450.0;   // ~2 ms: zoomed in, each hit is drawn where it really starts

    std::vector<juce::uint8> low, mid, high;

    int numFrames() const noexcept { return (int) low.size(); }
    bool isEmpty() const noexcept  { return low.empty(); }
};

/** Beat grid. Invalid when bpm == 0 (analysis failed or not run).
    One tempo: bpm and the time of beat 0 (a downbeat). With tempo changes (a reggaetón that rises
    to 130, a live track), `anchors` maps beat numbers to times: the tempo is constant between two
    anchors and the first and last stretches carry on before and after them. `bpm` then stays the
    main tempo (the longest stretch) and `firstBeatSeconds` the time of beat 0. */
struct BeatGrid
{
    struct Anchor { double time = 0.0, beat = 0.0; };
    using Anchors = std::vector<Anchor>;

    double bpm = 0.0;
    double firstBeatSeconds = 0.0;
    std::shared_ptr<const Anchors> anchors;      // null: one tempo

    bool isValid() const noexcept                 { return bpm > 1.0; }
    bool isVariable() const noexcept              { return isValid() && anchors != nullptr && anchors->size() >= 2; }
    double beatLengthSeconds() const noexcept     { return isValid() ? 60.0 / bpm : 0.0; }   // main tempo

    /** Fractional beat index at a time (0 at firstBeat). */
    double beatAt (double seconds) const noexcept
    {
        if (! isVariable()) return (seconds - firstBeatSeconds) / beatLengthSeconds();
        const auto& a = *anchors;
        const size_t i = segment (seconds, [] (const Anchor& x) { return x.time; });
        return a[i].beat + (seconds - a[i].time) * (a[i + 1].beat - a[i].beat) / (a[i + 1].time - a[i].time);
    }
    double timeOfBeat (double beat) const noexcept
    {
        if (! isVariable()) return firstBeatSeconds + beat * beatLengthSeconds();
        const auto& a = *anchors;
        const size_t i = segment (beat, [] (const Anchor& x) { return x.beat; });
        return a[i].time + (beat - a[i].beat) * (a[i + 1].time - a[i].time) / (a[i + 1].beat - a[i].beat);
    }
    double nearestBeatTime (double seconds) const noexcept { return timeOfBeat (std::round (beatAt (seconds))); }

    /** Length of the beat (seconds) and tempo at a time: the main ones when the grid has one tempo. */
    double beatLengthAt (double seconds) const noexcept
    {
        if (! isVariable()) return beatLengthSeconds();
        const auto& a = *anchors;
        const size_t i = segment (seconds, [] (const Anchor& x) { return x.time; });
        return (a[i + 1].time - a[i].time) / (a[i + 1].beat - a[i].beat);
    }
    double bpmAt (double seconds) const noexcept  { const double l = beatLengthAt (seconds); return l > 0.0 ? 60.0 / l : 0.0; }

    /** The whole grid moved in time (lines later when seconds > 0). */
    BeatGrid shifted (double seconds) const
    {
        BeatGrid g = *this;
        g.firstBeatSeconds += seconds;
        if (isVariable())
        {
            auto a = std::make_shared<Anchors> (*anchors);
            for (auto& x : *a) x.time += seconds;
            g.anchors = a;
        }
        return g;
    }

    /** Every line moved by a fraction of its own beat (½ beat: onto the off-beats), tempo changes kept. */
    BeatGrid shiftedByBeats (double beats) const
    {
        if (! isVariable()) return shifted (beats * beatLengthSeconds());
        BeatGrid g = *this;
        auto a = std::make_shared<Anchors> (*anchors);
        for (auto& x : *a) x.beat -= beats;
        g.anchors = a;
        g.firstBeatSeconds = g.timeOfBeat (0.0);
        return g;
    }

    /** Slowest and fastest tempo of the grid (both bpm when it has one tempo). */
    std::pair<double, double> bpmRange() const
    {
        if (! isVariable()) return { bpm, bpm };
        double lo = 1.0e9, hi = 0.0;
        for (size_t i = 0; i + 1 < anchors->size(); ++i)
        {
            const auto& p = (*anchors)[i]; const auto& q = (*anchors)[i + 1];
            const double b = 60.0 * (q.beat - p.beat) / (q.time - p.time);
            lo = std::min (lo, b); hi = std::max (hi, b);
        }
        return { lo, hi };
    }

    /** Beat numbers moved so the beat nearest `seconds` becomes a "1" (multiple of 4), lines kept. */
    BeatGrid renumberedForDownbeatAt (double seconds) const
    {
        BeatGrid g = *this;
        const double k = std::round (beatAt (seconds));
        const double off = std::fmod (std::fmod (k, 4.0) + 4.0, 4.0);
        if (isVariable())
        {
            auto a = std::make_shared<Anchors> (*anchors);
            for (auto& x : *a) x.beat -= off;
            g.anchors = a;
            g.firstBeatSeconds = g.timeOfBeat (0.0);
        }
        else
            g.firstBeatSeconds = timeOfBeat (off);
        return g;
    }

    /** Storage: [time, beat, time, beat, …] (void when one tempo). */
    static juce::var anchorsToVar (const std::shared_ptr<const Anchors>& a)
    {
        if (a == nullptr || a->size() < 2) return {};
        juce::Array<juce::var> v;
        for (const auto& x : *a) { v.add (std::round (x.time * 1.0e5) / 1.0e5); v.add (x.beat); }
        return v;
    }
    static std::shared_ptr<const Anchors> anchorsFromVar (const juce::var& v)
    {
        const auto* arr = v.getArray();
        if (arr == nullptr || arr->size() < 4) return {};
        auto a = std::make_shared<Anchors>();
        for (int i = 0; i + 1 < arr->size(); i += 2)
        {
            const Anchor x { (double) (*arr)[i], (double) (*arr)[i + 1] };
            if (! a->empty() && (x.time <= a->back().time || x.beat <= a->back().beat)) return {};   // must rise
            a->push_back (x);
        }
        return a;
    }

private:
    template <typename Key>
    size_t segment (double v, Key key) const noexcept
    {
        const auto& a = *anchors;
        size_t lo = 0, hi = a.size() - 1;              // segment [lo, lo+1] with key(a[lo]) <= v, clamped
        if (v <= key (a[1])) return 0;
        if (v >= key (a[hi - 1])) return hi - 1;
        while (hi - lo > 1)
        {
            const size_t mid = (lo + hi) / 2;
            if (key (a[mid]) <= v) lo = mid; else hi = mid;
        }
        return lo;
    }
};

namespace Analysis
{
    /** Builds the 3-band envelope (lows < 200 Hz, mids, highs > 2.5 kHz). */
    WaveformData computeWaveform (const juce::AudioBuffer<float>& audio, double sampleRate,
                                  const std::atomic<bool>* shouldAbort = nullptr);

    /** Estimates a constant tempo (70–180 BPM window) and the phase of beat 0.
        Returns an invalid grid if no confident periodicity is found. */
    BeatGrid detectBeatGrid (const juce::AudioBuffer<float>& audio, double sampleRate,
                             const std::atomic<bool>* shouldAbort = nullptr);

    /** Grid corrector: starting from a tempo the DJ confirmed (e.g. after ÷2), finds the exact BPM
        (±0.6 %) and phase on the kicks of the whole track, keeping the bar position closest to
        `approx`. Invalid input → returned unchanged. */
    BeatGrid refineGrid (const juce::AudioBuffer<float>& audio, double sampleRate, BeatGrid approx);

        /** A grid from another program (exported USB): same BPM and bar, beats moved onto the kicks of
        the whole track as decoded here (≤ 50 ms). Unchanged when the track has no clear kicks. */
    BeatGrid alignGridToKicks (const juce::AudioBuffer<float>& audio, double sampleRate, BeatGrid grid);

    /** How well a grid sits on the hits, measured on the drawn waveform (what the DJ sees):
        median offset of the hit starts from the lines, their spread, and the drift between the first
        and the last third of the track (a wrong BPM or a tempo that moves shows up as drift). */
    struct GridQuality { double offsetMs = 0, spreadMs = 0, driftMs = 0, startMs = 0; int hits = 0; };
    GridQuality evaluateGrid (const juce::AudioBuffer<float>& audio, double sampleRate, BeatGrid grid);

    /** Diagnostics: median start of the kicks relative to a grid's beats (ms, − = before the line). */
    double kickStartOffsetMs (const juce::AudioBuffer<float>& audio, double sampleRate, BeatGrid grid);

    /** Diagnostics: median position of the kick attacks relative to a grid's beats (ms, + = late). */
    double attackOffsetMs (const juce::AudioBuffer<float>& audio, double sampleRate, BeatGrid grid);

    /** Diagnostics: OpenMix's grid vs a reference grid, and where the attacks fall on the beat. */
    juce::String debugGrid (const juce::AudioBuffer<float>& audio, double sampleRate, BeatGrid reference);

    /** Estimates the musical key (chromagram + Krumhansl–Kessler profiles).
        Returns Camelot notation ("8A", "11B"…) or empty when the signal is too weak. */
    juce::String detectKey (const juce::AudioBuffer<float>& audio, double sampleRate,
                            const std::atomic<bool>* shouldAbort = nullptr);

    /** Camelot ↔ musical notation helpers. */
    /** Timeline correction for MP3s so grids and cues line up with club players and exported USB
        drives: > 0 = silence to prepend (samples the decoder trimmed), < 0 = samples to drop from
        the start (decoder delay this decoder keeps). Read-only peek at the header. */
    int mp3TrimmedLeadSamples (const juce::File&);
    /** Same, but 0 when the file was not decoded by the OS (our own MP3 decoder does not trim). */
    int mp3TrimmedLeadSamples (const juce::File&, const juce::AudioFormatReader&);

    /** Integrated loudness in LUFS (ITU-R BS.1770-4 / EBU R128: K-weighting,
        400 ms blocks, −70 LUFS absolute and −10 LU relative gates). Silence → −100. */
    double integratedLoudness (const juce::AudioBuffer<float>& audio, double sampleRate);
    /** True peak in dBTP (4× oversampled, as BS.1770): inter-sample peaks of a master at 0 dBFS. */
    double truePeakDb (const juce::AudioBuffer<float>& audio);

    juce::String camelotToMusical (const juce::String& camelot);
    bool camelotCompatible (const juce::String& a, const juce::String& b);
    /** Shifts a Camelot key by semitones (+1 semitone = +7 on the wheel). */
    juce::String transposeCamelot (const juce::String& camelot, int semitones);
    /** Smallest semitone shift (−6…+6) that makes `key` equal to `target` (or its relative). */
    int semitonesToMatch (const juce::String& key, const juce::String& target);
}

} // namespace om
