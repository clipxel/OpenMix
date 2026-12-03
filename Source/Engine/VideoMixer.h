#pragma once

#include "AudioEngine.h"
#include "VideoSource.h"
#include <optional>
#include <juce_gui_basics/juce_gui_basics.h>

namespace om
{

/** The video mix: the decks' pictures in step with their sound, plus layers of clips on top.

    Decks. The deck on the left and the one on the right, blended with the chosen transition by the
    crossfader: in LINK the audio crossfader moves sound and picture, in VIDEO it moves only the picture
    and in AUDIO only the sound (the picture stays). Songs without video show their title (or nothing).

    Clip layers (VJ pads). Two layers over the decks, eight pads each. A pad holds a video, an
    animated GIF or a picture (PNG with transparency for overlays). A layer plays one clip at a time,
    with its blend mode and opacity. A clip loops or plays once, may follow the tempo (its length
    becomes N beats), and when a pass ends it can move on by itself (autopilot: next, previous or
    random pad of the layer).

    Composition runs on a thread of its own at the output size; the panel and the output window
    just draw the result. Nothing is decoded while nobody looks (panel closed, output off). */
class VideoMixer : private juce::Timer,
                   private juce::Thread
{
public:
    explicit VideoMixer (AudioEngine&);
    ~VideoMixer() override;

    static bool available()                                { return VideoSource::available(); }

    //==== Decks ===============================================================
    /** The two decks on screen are mixed by the crossfader position: linked, the audio crossfader's
        (AUDIO · LINK · VIDEO = LINK); otherwise AudioEngine::videoCrossfader (moved in VIDEO, still in AUDIO). */
    bool linked() const noexcept                           { return engine.crossfaderTarget.load() == (int) AudioEngine::XfTarget::link; }
    enum Transition { fade = 0, cut, wipe, blinds, dip, numTransitions };
    static juce::StringArray transitionNames();

    std::atomic<int>   xfTarget { (int) AudioEngine::XfTarget::link };   // chosen with VIDEO on (AUDIO · LINK · VIDEO)
    std::atomic<int>   transition { fade };
    std::atomic<bool>  titles { true };                    // songs without video show title and artist
    std::atomic<bool>  blackout { false };                 // the output fades to black

    struct Layers { int left = -1, right = -1; float mix = 0.0f; };
    Layers layers() const;
    bool hasVideo (int deck) const;
    bool isOpening (int deck) const;
    /** One deck's picture (panel previews). Message thread. */
    void paintDeck (juce::Graphics&, juce::Rectangle<float>, int deck) const;

    //==== Clip layers =========================================================
    static constexpr int numLayers = 2, numPads = 8;
    enum Blend { normal = 0, add, screen, multiply, lighten, darken, difference, lumaKey, numBlends };
    static juce::StringArray blendNames();
    enum PlayMode { loop = 0, once };
    enum After { stay = 0, next, previous, random };       // autopilot when a pass ends
    static juce::StringArray afterNames();

    struct Clip
    {
        juce::File file;
        int playMode = loop, after = stay, beats = 0;      // beats > 0: one pass lasts that many beats
        juce::Image thumb;
        bool empty() const                                 { return file == juce::File(); }
    };
    /** Files a pad takes: videos, animated GIFs and pictures. */
    static juce::StringArray clipExtensions();
    static bool isClipFile (const juce::File& f)
    {
        return clipExtensions().contains (f.getFileExtension().trimCharactersAtStart (".").toLowerCase());
    }
    const Clip& clip (int layer, int pad) const            { return clips[(size_t) layer][(size_t) pad]; }
    void loadClip (int layer, int pad, const juce::File&);
    void setClipOptions (int layer, int pad, int playMode, int after, int beats);
    void clearClip (int layer, int pad);
    void trigger (int layer, int pad);                      // plays it from the start (again if playing)
    void stopLayer (int layer);
    int  playingPad (int layer) const                       { return layerState[(size_t) layer].pad; }
    bool layerLoading (int layer) const                     { return layerState[(size_t) layer].loading; }
    std::array<std::atomic<int>, numLayers>   layerBlend { { normal, screen } };
    std::array<std::atomic<float>, numLayers> layerOpacity { { 1.0f, 1.0f } };

    //==== Output ==============================================================
    /** Decode and compose only while the panel or the output is showing. Message thread. */
    void setActive (bool);
    bool isActive() const noexcept                         { return active; }
    void setCanvasSize (int width, int height);
    juce::Point<int> canvasSize() const noexcept           { return { canvasW.load(), canvasH.load() }; }
    /** The composed picture (opaque, canvas size). Any thread. */
    juce::Image frame() const;
    juce::uint32 frameCount() const noexcept               { return composed.load(); }

    /** Pads, layers and options, to keep between sessions. */
    juce::var saveState() const;
    void loadState (const juce::var&);
    std::function<void()> onClipsChanged;                  // a thumbnail arrived, a clip started or stopped

    /** A clip picture blended over `dst` (centred), as the layers do. Tests. */
    static void blendForTest (juce::Image& dst, const juce::Image& src, int mode, float opacity);

private:
    void timerCallback() override;
    void run() override;
    void compose();
    void refreshTitleCard (int deck);
    void openClipFor (int layer, int pad);

    AudioEngine& engine;
    bool active = false;
    std::atomic<int> canvasW { 1280 }, canvasH { 720 };
    juce::ThreadPool opener { 2 };
    juce::CriticalSection resultsLock;
    struct Result { int deck, layer, pad, generation; std::shared_ptr<VideoSource> source; juce::Image thumb; };
    std::vector<Result> results;

    // Decks (message thread, published to the compositor under `picLock`).
    std::array<juce::File, AudioEngine::numDecks> wanted;
    std::array<const void*, AudioEngine::numDecks> titleFor {};
    std::array<int, AudioEngine::numDecks> generation {};
    std::array<std::shared_ptr<VideoSource>, AudioEngine::numDecks> sources;
    std::array<juce::Image, AudioEngine::numDecks> titleCards;
    std::array<bool, AudioEngine::numDecks> opening {};

    // Clip layers.
    std::array<std::array<Clip, numPads>, numLayers> clips;
    struct ClipClock
    {
        std::atomic<double> startMs { 0.0 }, speed { 1.0 }, length { 0.0 };
        std::atomic<int> playMode { loop };
        double now() const;                                // seconds into the clip
        double elapsed() const;                            // seconds played since it started (all passes)
    };
    struct LayerState
    {
        int pad = -1, generation = 0;
        bool loading = false;
        std::shared_ptr<VideoSource> source;
        std::shared_ptr<ClipClock> clock;
        juce::int64 passes = 0;
    };
    std::array<LayerState, numLayers> layerState;
    juce::Random rng;

    mutable juce::SpinLock picLock;                         // what the compositor reads
    struct Pictures
    {
        std::array<std::shared_ptr<VideoSource>, AudioEngine::numDecks> decks;
        std::array<juce::Image, AudioEngine::numDecks> titles;
        std::array<std::shared_ptr<VideoSource>, numLayers> clips;
    } pictures;
    void publishPictures();

    std::array<juce::Image, 3> pool;
    mutable juce::SpinLock frameLock;
    juce::Image published;
    std::atomic<juce::uint32> composed { 0 };
    float blackLevel = 0.0f;                                // compositor thread: 1 = fully black
};

} // namespace om
