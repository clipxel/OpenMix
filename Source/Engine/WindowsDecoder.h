#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

namespace om
{

/** Windows: songs the built-in decoders cannot read (M4A / AAC / ALAC / MP4 and anything else Windows
    itself plays) are decoded with Media Foundation, the system's own decoders. Elsewhere it returns
    nothing: macOS already reads them through Core Audio. */
namespace WindowsDecoder
{
    std::unique_ptr<juce::AudioFormatReader> open (const juce::File&);

    /** A reader over decoded audio held in memory (interleaved floats). */
    std::unique_ptr<juce::AudioFormatReader> fromInterleaved (std::vector<float> pcm, int channels, double sampleRate);
}

} // namespace om
