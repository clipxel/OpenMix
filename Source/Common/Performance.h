#pragma once

#include <juce_core/juce_core.h>
#include <atomic>

namespace om::Performance
{

/** How much OpenMix asks of the computer. Chosen once by a short scan the first time OpenMix opens
    (Configuración › Diagnóstico lets the DJ change it or scan again).
      - full:   everything (neural grid with tempo changes, stems while loading, 60 fps).
      - normal: the same, stems in RÁPIDO, library analysed one track at a time.
      - light:  for low-end machines: classic grid (constant BPM), no automatic stems, 30 fps. */
enum class Profile { full = 0, normal = 1, light = 2 };

struct Scan
{
    juce::String cpu;
    int cores = 0, threads = 0, ramGb = 0;
    bool avx2 = false, neuralAvailable = false;
    double secondsPerTrack = 0.0;      // estimated library analysis of a 3.5-minute track
    Profile suggested = Profile::normal;
    juce::String summary() const;      // one line for the DJ
};

/** Measures this computer (about 1–3 s of work). Call off the message thread. */
Scan scan();

Profile current() noexcept;
void setCurrent (Profile) noexcept;

const char* name (Profile) noexcept;           // "COMPLETO", "NORMAL", "LIVIANO"
juce::String explain (Profile);                // what the profile turns on and off

// What the rest of OpenMix reads.
bool neuralGrid() noexcept;                    // Beat This! (beat / downbeat and tempo changes)
int analysisJobs() noexcept;                   // library tracks analysed at the same time
int frameRate() noexcept;                      // screen refresh

} // namespace om::Performance
