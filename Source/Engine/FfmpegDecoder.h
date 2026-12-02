#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

namespace om
{

/** Every other audio format (WMA, Opus, APE, WavPack, DSD, Musepack, TTA, AC3 / DTS, AMR, RealAudio,
    MKA / WebM, the sound of video files…) through FFmpeg's decoders. The FFmpeg libraries (LGPL,
    decoders only) are shipped next to OpenMix and loaded at run time, never linked: without them this
    simply finds nothing and the other decoders keep working. */
namespace FfmpegDecoder
{
    bool available();

    /** The whole file decoded to stereo floats (very high rates such as DSD come down to 88.2 / 96 kHz). */
    std::unique_ptr<juce::AudioFormatReader> open (const juce::File&);

    struct Tags { juce::String title, artist, album, genre, comment, key; double bpm = 0.0, seconds = 0.0; };
    /** Tags and duration without decoding (false if FFmpeg cannot read the file). */
    bool readTags (const juce::File&, Tags&);

    /** Extensions of the audio files only FFmpeg reads (lower case, no dot). */
    const juce::StringArray& extensions();
}

} // namespace om
