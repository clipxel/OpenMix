#pragma once

#include <juce_core/juce_core.h>
#include <array>

namespace om
{

enum class ViewLayout { openMix, virtualDj, serato, rekordbox, traktor };

/** Stable keys (saved control positions use them): never rename. */
inline constexpr std::array<const char*, 5> viewLayoutNames {
    "OpenMix", "VirtualDJ Pro", "Serato", "rekordbox", "Traktor"
};
/** What the DJ sees. Since 3.0 the VirtualDJ-style layout is the main one, called OpenMix,
    and the original OpenMix layout is called Alternativa. */
inline constexpr std::array<const char*, 5> viewLayoutTitles {
    "Alternativa", "OpenMix", "Serato", "rekordbox", "Traktor"
};
/** Menu order: OpenMix first. */
inline constexpr std::array<int, 5> viewLayoutMenuOrder { 1, 0, 2, 3, 4 };

/** Arrangement and user-adjustable panel sizes. */
struct Workspace
{
    ViewLayout layout = ViewLayout::virtualDj;
    int  laneHeight = 60;          // per-deck waveform lane (points)
    float libraryRatio = 0.5375f;  // share of the area below waveforms + FX given to the library

    static constexpr int minLane = 36, maxLane = 200;

    static Workspace defaults() { return {}; }

    juce::var toVar() const
    {
        auto o = std::make_unique<juce::DynamicObject>();
        o->setProperty ("view", (int) layout);
        o->setProperty ("lane", laneHeight);
        o->setProperty ("ratio", libraryRatio);
        return juce::var (o.release());
    }

    static Workspace fromVar (const juce::var& v)
    {
        Workspace w;
        w.layout = ViewLayout::openMix;   // settings saved before the view existed
        if (v.hasProperty ("view")) w.layout = (ViewLayout) juce::jlimit (0, (int) viewLayoutNames.size() - 1, (int) v["view"]);
        if (v.hasProperty ("lane"))  w.laneHeight = juce::jlimit (minLane, maxLane, (int) v["lane"]);
        if (v.hasProperty ("ratio")) w.libraryRatio = juce::jlimit (0.12f, 0.75f, (float) (double) v["ratio"]);
        return w;
    }
};

} // namespace om
