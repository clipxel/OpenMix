#pragma once

#include "../Components/Controls.h"
#include "../../Engine/VideoMixer.h"

namespace om
{

class VideoOutputWindow;

/** VIDEO in the middle of the mixer, where the OpenMix mark sits: the master picture (what goes out),
    what the crossfader moves (AUDIO · LINK · VIDEO) and SALIDA. AUDIO: the crossfader mixes the sound and
    the picture stays; VIDEO: it mixes the picture and the sound stays; LINK: both (the picture follows
    what is heard). SALIDA, or a click on the picture, opens the
    output (second screen or projector), the transition, titles and blackout. The decks show their own
    video in place of the platter, and the clips are a page of the deck pads. */
class VideoMonitor : public juce::Component,
                     public juce::SettableTooltipClient,
                     private juce::Timer
{
public:
    VideoMonitor (VideoMixer&, AudioEngine&);
    ~VideoMonitor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

    /** VIDEO on or off (decoding only happens while it is on or the output is open). */
    void setVideoMode (bool on);
    bool isOutputOpen() const noexcept                      { return output != nullptr; }
    void openOutput (int display, bool fullScreen);         // display: index in the desktop's list, −1 window
    void closeOutput();
    int  outputDisplay() const noexcept                     { return lastDisplay; }
    void setOutputDisplay (int d)                           { lastDisplay = d; }
    /** Snapshots: decode and compose although nothing is on a screen. */
    void setForceActive (bool f)                            { forceActive = f; updateActive(); }
    void showMenu (juce::Component* anchor);

    std::function<void()> onActivityChanged;               // the output opened or closed
    std::function<void()> onSettingsChanged;               // something worth saving changed

private:
    void timerCallback() override;
    void updateActive();
    void setTarget (int);                                   // AudioEngine::XfTarget
    juce::Rectangle<int> pictureArea() const;

    VideoMixer& mixer;
    AudioEngine& engine;
    Segmented target { { "AUDIO", "LINK", "VIDEO" } };
    Button outputBtn { "SALIDA" };
    std::unique_ptr<VideoOutputWindow> output;
    int lastDisplay = 1;
    juce::uint32 lastFrame = 0;
    bool videoMode = false, forceActive = false;
};

} // namespace om
