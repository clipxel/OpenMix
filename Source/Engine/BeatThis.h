#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include <vector>

namespace om::BeatThis
{

/** Beat This! (CPJKU, ISMIR 2024, MIT): a small neural network that marks, 50 times a second, how
    likely a beat and a downbeat ("1" of the bar) are. OpenMix still places the grid lines on the
    hits to the millisecond; the network settles which hits are the beats (not the off-beats) and
    which beat is the "1". Runs on the ONNX Runtime the stems already load, from the model file
    `beat_this_small.onnx` (bundled, or in <data>/Analysis). Without either, it is skipped. */
struct Activations
{
    static constexpr double fps = 50.0;
    std::vector<float> beat, downbeat;     // probabilities 0–1, one per frame
    bool empty() const noexcept { return beat.empty(); }
};

constexpr const char* modelName = "beat_this_small.onnx";

juce::File modelFile();        // the file that would be used (may not exist)
bool available();              // runtime and model present

/** Activations for a whole track (any channel count and sample rate). Empty when unavailable,
    aborted or failed. Thread-safe. */
Activations analyse (const juce::AudioBuffer<float>& audio, double sampleRate, const std::atomic<bool>* abortFlag = nullptr);

/** The log-mel spectrogram the network reads (22.05 kHz, 1024/441, 128 bands 30 Hz–11 kHz), frames × 128.
    Exposed for the self-test against the reference implementation. */
std::vector<float> logMel (const float* mono22k, int numSamples, int& frames);

/** Runs the network on a spectrogram (frames × 128); fills logits. */
bool runNetwork (const std::vector<float>& spect, int frames, std::vector<float>& beatLogits, std::vector<float>& downLogits);

} // namespace om::BeatThis
