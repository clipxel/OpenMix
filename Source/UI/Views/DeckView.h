#pragma once
#include "../Workspace.h"

#include "WaveformViews.h"
#include "../../Engine/AudioEngine.h"
#include "../../Engine/VideoMixer.h"

namespace om
{

/** Flat virtual platter: deck-coloured ring shows track progress, a marker
    rotates at 33⅓ rpm with the real playhead; centre shows elapsed/remaining. */
class JogWheel : public juce::Component
{
public:
    explicit JogWheel (Deck&);
    void refresh();
    /** VIDEO on: the platter becomes the deck's picture (dragging it still scratches). */
    void setVideo (const VideoMixer* v)            { if (v != video) { video = v; repaint(); } }
    /** How the platter is drawn: 0 OpenMix, 1 rekordbox (BPM in the middle), 2 Serato (white, BPM, pitch, times). */
    void setFace (int f)                           { if (f != face) { face = f; repaint(); } }
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;

private:
    float angleAt (juce::Point<float>) const;
    void paintVideo (juce::Graphics&);
    void paintRekordbox (juce::Graphics&);
    void paintSerato (juce::Graphics&);
    int face = 0;
    Deck& deck;
    const VideoMixer* video = nullptr;
    float lastX = 0.0f;
    float lastAngle = 0.0f;
    bool dragging = false, wasPlaying = false;
    double lastPos = -1.0;
};

//==============================================================================
/** Small dot beside the pitch fader, at its 0 % mark: click = glide back to 0 %, double = jump. */
class PitchZeroDot : public juce::Component, public juce::SettableTooltipClient
{
public:
    std::function<void()> onClick;
    void setState (bool gliding, bool atZero, juce::Colour c)
    {
        if (gliding == lit && atZero == zero && c == col) return;
        lit = gliding; zero = atZero; col = c; repaint();
    }
    void paint (juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat().withSizeKeepingCentre (7.0f, 7.0f);
        if (lit || over) { g.setColour (col.withAlpha (lit ? 0.35f : 0.18f)); g.fillEllipse (r.expanded (3.0f)); }
        g.setColour (lit ? col : zero ? col.withAlpha (0.35f) : col.withAlpha (0.8f));
        g.fillEllipse (r);
    }
    void mouseDown (const juce::MouseEvent&) override  { if (onClick) onClick(); }
    void mouseEnter (const juce::MouseEvent&) override { over = true; repaint(); }
    void mouseExit (const juce::MouseEvent&) override  { over = false; repaint(); }

private:
    bool lit = false, zero = true, over = false;
    juce::Colour col;
};

class DeckView : public juce::Component,
                 public juce::FileDragAndDropTarget,
                 public juce::DragAndDropTarget
{
public:
    DeckView (AudioEngine&, int deckIndex);

    void setShowJog (bool);
    /** The VIDEO pad page plays clips of this mixer (layer 1 on decks 1 / 3, layer 2 on decks 2 / 4). */
    void setVideoMixer (VideoMixer& m)             { videoMixer = &m; }
    /** VIDEO on: the jog shows the deck's video. */
    void setVideoMode (bool);
    bool isShowingJog() const noexcept { return showJog; }
    void setDense (bool d)             { dense = d; resized(); }

    /** Pull engine state into controls. Called every frame. */
    void refresh();

    void showMessage (const juce::String& text, bool isError);

    std::function<void (const juce::File&)> onLoadRequest;
    std::function<void()> onStemSettings;          // the stems mode or "separate on load" changed (to save)

    /** Keyboard / MIDI: PAD 1–8 of the current pad page, and the next page. */
    void externalPad (int pad, float velocity, bool shifted) { if (velocity > 0.0f) padDown (pad, shifted, velocity); else if (! shifted) padUp (pad); }
    std::unique_ptr<juce::Component> makeGridEditor();   // the GRID callout's content (also for snapshots)
    void nextPadPage();
    void setViewLayout (ViewLayout, bool showWave);
    void zoomLocalWaveform (double factor);
    void showPadPage (int page)                    { if (juce::isPositiveAndBelow (page, numPadModes)) setPadMode ((PadMode) page); }
    /** Controller light of PAD 1–8 in the current page (Actions::Led: 0 off, 1 dim, 2 on, 3 blink). */
    int padLed (int pad) const;
    juce::Colour padColour (int pad, int level) const;
    bool isPadPage (int page) const { return (int) padMode == page; }
    /** VirtualDJ view: the deck's three effects as FX rows inside the deck (instead of the effects row). */
    void setDeckFx (bool on)                       { if (on != deckFxRows) { deckFxRows = on; resized(); repaint(); } }

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void resized() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int, int) override;
    void fileDragEnter (const juce::StringArray& f, int x, int y) override { fileDragMove (f, x, y); }
    void fileDragMove (const juce::StringArray& f, int x, int y) override;
    void fileDragExit (const juce::StringArray&) override              { setDragArea ({}); }
    bool isInterestedInDragSource (const SourceDetails&) override;
    void itemDropped (const SourceDetails&) override;
    void itemDragEnter (const SourceDetails& d) override               { itemDragMove (d); }
    void itemDragMove (const SourceDetails& d) override                { setDragArea (dropArea (d.localPosition.toInt(), false)); }
    void itemDragExit (const SourceDetails&) override                  { setDragArea ({}); }

private:
    juce::Rectangle<int> dragArea;                                  // what a drop here would land on (highlighted)
    void setDragArea (juce::Rectangle<int> a)                       { if (a != dragArea) { dragArea = a; repaint(); } }
    juce::Rectangle<int> dropArea (juce::Point<int> at, bool clips) const;
    int padAt (juce::Point<int> at) const;

    enum class PadMode { hotCue = 0, roll, loop, savedLoop, jump, cueLoop, slicer, slicerLoop, sampler, velocitySampler, stems, video };
    static constexpr int numPadModes = 12;
    static constexpr std::array padPageOrder { PadMode::hotCue, PadMode::roll, PadMode::slicer, PadMode::sampler,
                                               PadMode::cueLoop, PadMode::savedLoop, PadMode::slicerLoop, PadMode::velocitySampler };
    /** Every page in the order of the drop-down and the arrows. */
    static constexpr std::array padMenuOrder { PadMode::hotCue, PadMode::savedLoop, PadMode::cueLoop, PadMode::roll, PadMode::slicer,
                                               PadMode::slicerLoop, PadMode::sampler, PadMode::velocitySampler, PadMode::stems,
                                               PadMode::loop, PadMode::jump, PadMode::video };
    static constexpr int padPageRowsHeight = 24;

    void setPadMode (PadMode);
    void layoutLoopAndPads (juce::Rectangle<int> loopRow, int padRowH);
    void padDown (int index, bool shift, float velocity = 1.0f);
    void chooseSample (int slot);
    std::unique_ptr<juce::FileChooser> sampleChooser;
    void padUp (int index);
    void padRightClick (int index);
    void updatePads();
    void cyclePitchRange();
    /** Stems of the loaded track: true when they exist or are being made; otherwise offers the download. */
    bool ensureStems();
    void stemsMenu (juce::Component* target);
    void stemPad (int pad, bool shift);
    int videoLayer() const noexcept                { return index % 2; }
    void videoPad (int pad, bool shift);
    void videoPadMenu (int pad);
    void chooseClip (int pad);
    VideoMixer* videoMixer = nullptr;
    bool videoMode = false;
    std::unique_ptr<juce::FileChooser> clipChooser;

    AudioEngine& engine;
    Deck& deck;
    const int index;

    OverviewWaveform overview;
    ScrollingWaveform localWaveform;
    ViewLayout viewLayout = ViewLayout::openMix;
    double localWaveSeconds = 8.0;
    JogWheel jog;

    Button sync { "SYNC", Icon::none, Button::Style::standard };
    Button cue  { "CUE", Icon::none, Button::Style::transport };
    Button play { {}, Icon::playPause, Button::Style::transport };
    Button quantize { "Q" }, keyLock { {}, Icon::lock }, slip { "SLIP" };
    Button reverseBtn { "REV" }, brakeBtn { "BRAKE" }, censorBtn { "CENSOR" };
    Button vinylBtn { "VINYL" };
    Button stemsBtn { "STEMS" };                   // separate this deck's songs into stems (on) or not
    juce::String shownStemsText;
    Button gridBtn { "GRID" };
    void openGridEditor();

    Fader pitch { true, true };
    Button pitchRange { "±8%"_u, Icon::none, Button::Style::ghost };
    std::array<Button, 2> deckPick { Button { {}, Icon::none, Button::Style::segment },   // this side's two decks (1 | 3, 2 | 4),
                                     Button { {}, Icon::none, Button::Style::segment } }; // as VirtualDJ's deck buttons
    Button bendDown { {}, Icon::minus }, bendUp { {}, Icon::plus };
    PitchZeroDot pitchZero;

    // Loop row
    Button loopHalf { "½"_u }, loopDouble { "2×"_u }, loopToggle { "LOOP", Icon::loop };
    Button loopIn { "IN" }, loopOut { "OUT" };
    Button jumpBack { {}, Icon::chevronLeft }, jumpFwd { {}, Icon::chevronRight };

    // Pads
    /** The pad page, chosen from a drop-down (like VirtualDJ) or stepped with the arrows. */
    struct PadPageButton : juce::Button
    {
        PadPageButton() : juce::Button ({}) {}
        juce::Colour tint;
        void paintButton (juce::Graphics&, bool over, bool down) override;
    } padPageBtn;
    Button padPrev { {}, Icon::chevronLeft, Button::Style::ghost }, padNext { {}, Icon::chevronRight, Button::Style::ghost };
    void showPadPageMenu();
    void stepPadPage (int direction);
    juce::String padPageName (PadMode) const;
    std::array<std::unique_ptr<Button>, 8> pads;
    PadMode padMode = PadMode::hotCue;
    PadMode padBeforeVideo = PadMode::hotCue;

    bool showJog = true, dense = false;
    juce::String message;
    bool messageIsError = false;
    juce::uint32 messageUntil = 0;

    // Painted header regions
    juce::Rectangle<int> keyArea;
    juce::Rectangle<int> headerArea, infoArea, loopLabelArea, pitchValueArea, padArea, bodyArea;

    // VirtualDJ view: the deck as in VirtualDJ (FX · EXTRA over PADS · LOOP on the outside; platter,
    // pitch and CUE / PLAY / SYNC on the mixer side).
    bool deckFxRows = false, vdjLayout = false;
    void layoutVirtualDj (juce::Rectangle<int> body);
    void layoutVideoDeck (juce::Rectangle<int> body);
    struct FxRow
    {
        Button type { "ECHO" };                    // clic: effect on / off
        Button arrow { {}, Icon::chevronDown };     // the list of effects
        Fader level { false };
        Button edit { {}, Icon::settings, Button::Style::ghost };
        int lastType = -1;
    };
    std::array<FxRow, 3> fxRows;
    void showFxEditor (int slot);
    std::vector<std::pair<juce::Rectangle<int>, juce::String>> sideLabels;   // FX, EXTRA, PADS, LOOP strips
    juce::Rectangle<int> loopBarArea, deckTab, pitchFrame;
    Button ejectBtn { {}, Icon::eject, Button::Style::ghost }, stopBtn { {}, Icon::stop, Button::Style::ghost };
    Button pitchBack { {}, Icon::chevronRight, Button::Style::ghost };   // the arrow by the pitch: back to 0 % gradually
    void showDeckOptions();                         // the gear: pitch range, grid editor
    Fader userSlider { false };                    // EXTRA's slider: the key (tonalidad)
    int vdjSplitY = -1;

    // Traktor, rekordbox and Serato views: each program's deck, control by control (see layoutSkin).
    enum class Skin { none, traktor, rekordbox, serato };
    Skin skin = Skin::none;
    int shownLook = -1;                             // 0 OpenMix, 1 VirtualDJ, 2 Traktor, 3 rekordbox, 4 Serato
    void applyLook (int look);
    void layoutTraktor (juce::Rectangle<int>);
    void layoutRekordbox (juce::Rectangle<int>);
    void layoutSerato (juce::Rectangle<int>);
    void paintSkin (juce::Graphics&);
    void refreshSkin();
    void setLoopSize (double beats);
    void showOnly (std::initializer_list<juce::Component*>, bool withPads);
    Button masterBtn { "MASTER" }, cupBtn { "CUP" }, keySyncBtn { "KEY SYNC" }, syncOffBtn { "OFF" };
    Button toStartBtn { {}, Icon::chevronLeft, Button::Style::ghost };   // back to the start of the track
    Button advBtn { {}, Icon::chevronDown, Button::Style::ghost };       // Traktor: the pads under the deck
    Button keyDown { {}, Icon::chevronLeft, Button::Style::ghost }, keyUp { {}, Icon::chevronRight, Button::Style::ghost };
    Button auBtn { "AU" }, maBtn { "MA" }, activeBtn { "ACTIVE" }, editGridBtn { "Edit Grid", Icon::none, Button::Style::ghost };
    std::array<Button, 8> loopSizeBtns;             // Serato: eight sizes; Traktor: three
    std::array<Button, 4> padModeBtns;              // Serato: cue points, saved loops, roll, sampler
    int loopFirst = 0;                              // first size shown (index in skinLoopSizes)
    bool skinPadsOpen = false, rbManual = false;
    juce::Rectangle<int> skinArt, skinTitle, skinTime, skinBpm, skinLetter, skinKey, skinPhase, skinNum, skinLoopBox, skinBlock;

    // Repaint gating for header text
    juce::String lastHeaderKey;
};

} // namespace om
