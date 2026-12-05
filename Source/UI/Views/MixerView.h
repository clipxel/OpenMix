#pragma once

#include "../Components/Controls.h"
#include "../../Engine/AudioEngine.h"

namespace om
{

/** Two-channel club mixer laid out like the flagship four-channel ones, reduced to two channels:

      MASTER · HEADPHONES  |  CH 1  ·  CH 2  |  BEAT FX
                           |  SOUND COLOR FX |
                           |   crossfader    |

    Every control is bound to an engine atomic and re-synchronised each frame, so positions always
    equal engine state. */
/** X-PAD: touch a position and the effect plays with that BEAT while you hold it (switching itself on
    if it was off); let go and it goes back to how it was. */
class XPad : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit XPad (AudioEngine& e) : engine (e) {}
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void refresh()                                 { repaint(); }

private:
    int segments() const;
    int indexAt (int segment) const;
    int segmentAt (int x) const;
    void touch (int x);
    AudioEngine& engine;
    int held = -1;
    float savedParam = 0.0f, savedTime = 0.0f;
    bool savedOn = false;
};

class MixerView : public juce::Component
{
public:
    explicit MixerView (AudioEngine&);

    void refresh();
    /** BEAT FX workspace shows the effect section at the side; the 3 FX workspace hides it. */
    void setShowBeatFx (bool);
    bool showsBeatFx() const noexcept               { return showBeatFx; }
    void paint (juce::Graphics&) override;
    void resized() override;
    std::function<void()> onStemEqChanged;
    /** VIDEO: a picture between the channels, in place of the OpenMix mark (nullptr: the mark).
        The channels make room for it. */
    void setCentreView (juce::Component*);          // the EQ button switched frequencies ↔ stems (to save)
    /** VirtualDJ view: EQ and filter in a column on the outside, GAIN over the fader, headphones under it. */
    void setVirtualDjStyle (bool v)                 { if (v != vdjStyle) { vdjStyle = v; resized(); repaint(); } }
    std::function<void()> onToggleVideo;            // VirtualDJ's Video tab
    void setVideoOn (bool v)                         { videoTabBtn.setToggleState (v, juce::dontSendNotification); videoTabBtn.setButtonText (v ? "APAGAR VIDEO" : "ACTIVAR VIDEO"); }

private:
    // VirtualDJ view: its mixer. Tabs AUDIO · Video · Scratch · MAESTRO; on AUDIO, per channel the EQ and the
    // filter (colour FX) on the outside, GAIN over the fader and the headphones under it, the meters in the
    // middle and the crossfader in its box. ▾ by the first EQ knob: EQ on frequencies or on stems;
    // ▾ by the filter: that channel's colour FX.
    bool vdjStyle = false, vdjShown = false, vdjInit = false;
    int vdjTab = 0;
public:
    void setVdjTabForSnapshot (int t) { vdjTab = juce::jlimit (0, 3, t); setVdjVisibility (true); resized(); repaint(); }
private:
    std::array<Button, 4> vdjTabs { Button { "AUDIO", Icon::none, Button::Style::segment }, Button { "Video", Icon::none, Button::Style::segment },
                                    Button { "Scratch", Icon::none, Button::Style::segment }, Button { "MAESTRO", Icon::none, Button::Style::segment } };
    std::array<Button, 2> eqMenuBtn, colorMenuBtn;
    Button videoTabBtn { "ACTIVAR VIDEO" };
    juce::Rectangle<int> vdjCentre, vdjXfBox, vdjTabRow;
    juce::Rectangle<int> maestroBox[2], maestroGr;   // MAESTRO tab: the two framed groups and the limiter reading
    juce::String vdjLabelKey;
    void layoutVirtualDj();
    void setVdjVisibility (bool vdj);
    void updateVdjLabels();
    void showEqMenu (int side);
    void showColorMenu (int side);
    struct Strip
    {
        Strip (int deckIndex);
        int index;
        Knob trim { {}, true }, hi { {}, true }, mid { {}, true }, low { {}, true }, color { "COLOR", true };   // gain and EQ: no caption (tooltip)
        Button cue { "CUE", Icon::headphones };
        Fader fader { true };
        LevelMeter meter { true };
        Segmented assign { { "A", "THRU", "B" } };
        float shownAutoGain = 1000.0f;         // auto-gain shown in the GAIN tooltip
    };

    void bindStrip (Strip&);
    void selectColor (int c);                 // SOUND COLOR FX button: lights it, or switches it off
    void showFxMenu();
    void showTargetMenu();

    AudioEngine& engine;
    std::array<std::unique_ptr<Strip>, AudioEngine::numDecks> strips;   // one per deck; the two on screen are shown
    Strip& side (int s)                                 { return *strips[(size_t) engine.visibleDeck (s)]; }
    std::pair<int, int> shown { 0, 1 };                 // decks laid out last time

    // Master / headphones
    Knob masterKnob { "MASTER", false };
    Button limBtn { "LIM" };
    Button eqModeBtn { "STEMS" };                // between the channels: EQ knobs on frequencies or on stems
    bool shownStemEq = false;
    float grDb = 0.0f;           // displayed gain reduction (with decay)
    bool limHot = false;         // LIM in red: the limiter is squashing (more than 3 dB)
    juce::Rectangle<int> grArea;
    LevelMeter masterMeter { true };
    Knob cueMix { "MIXING", true }, phones { "LEVEL", false };
    Fader crossfader { false, true };
    Segmented curve { { "SUAVE", "CORTE", "POTENCIA" } };

    // SOUND COLOR FX
    std::array<std::unique_ptr<Button>, (size_t) ChannelStrip::Color::numColors> colorBtns;
    Knob colorParam { "PARAMETER", false };
    int colorSelected = (int) ChannelStrip::Color::filter;       // −1: none lit

    // BEAT FX
    Button beatDown { {}, Icon::chevronLeft, Button::Style::ghost }, beatUp { {}, Icon::chevronRight, Button::Style::ghost };
    Button fxSelect { "ECHO", Icon::chevronDown, Button::Style::standard }, chSelect { "MASTER", Icon::chevronDown, Button::Style::standard };
    std::array<std::unique_ptr<Button>, 3> bandBtns;              // FX FREQUENCY: LOW · MID · HI
    Knob fxLevel { "LEVEL/DEPTH", false }, fxTime { "TIME", false };
    Button tapBtn { "TAP" }, autoBtn { "AUTO" };
    XPad xpad { engine };
    Button fxOn { "ON/OFF" };
    int lastFxType = -1;
    bool showBeatFx = true, wantBeatFx = true;
    void applyBeatFxVisibility (bool);

    juce::Rectangle<int> masterArea, clipLabelArea, phonesArea, colorArea, fxArea, fxDisplay, logoArea;
    bool masterClipShown = false;
    juce::Component* centreView = nullptr;
    juce::String shownFx, shownBeat, shownTarget;
};

} // namespace om
