#pragma once

#include "../Components/Controls.h"
#include "../../Engine/AudioEngine.h"
#include "../../Control/ControllerLibrary.h"

namespace om
{

/** A rounded button of the top bar: icon, name and (for menus) a small arrow. Lit = tinted in its colour. */
class BarChip : public juce::Button
{
public:
    BarChip (const juce::String& name, Icon i, bool menu = false) : juce::Button (name), icon (i), chevron (menu) {}
    void setLitColour (juce::Colour c)             { lit = c; repaint(); }
    void setIconOnly (bool b)                      { iconOnly = b; repaint(); }
    int idealWidth() const;
    void paintButton (juce::Graphics&, bool over, bool down) override;
private:
    Icon icon;
    bool chevron, iconOnly = false;
    juce::Colour lit;
};

/** One part of the status capsule: a small caption ("AUDIO") over what is going on, with a coloured dot.
    The DSP part shows a little meter instead of a dot. */
class StatusChip : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit StatusChip (juce::String cap) : caption (std::move (cap)) { setMouseCursor (juce::MouseCursor::PointingHandCursor); }
    void set (const juce::String& text, juce::Colour, float meter = -1.0f);
    /** Shows a small stereo level meter (0…1 each side) instead of caption and text. */
    void setVu (float l, float r, bool clip);
    int idealWidth() const;
    std::function<void()> onClick;
    void paint (juce::Graphics&) override;
    void mouseUp (const juce::MouseEvent& e) override   { if (onClick && contains (e.getPosition())) onClick(); }
    void mouseEnter (const juce::MouseEvent&) override  { repaint(); }
    void mouseExit (const juce::MouseEvent&) override   { repaint(); }
private:
    juce::String caption, text;
    juce::Colour col;
    float meter = -1.0f;
    bool vu = false, vuClip = false;
    float vuL = 0.0f, vuR = 0.0f;
};

/** REC: a red dot; while recording, a red capsule with the running time. */
class RecButton : public juce::Button
{
public:
    RecButton() : juce::Button ("REC") {}
    void paintButton (juce::Graphics&, bool over, bool down) override;
};

/** QUANTIZE: one small "Q" for all decks. Lit: cues, loops and jumps land on the grid.
    Right click: resolution (1, 1/2, 1/4, 1/8 beat). */
class QuantizeButton : public juce::Button
{
public:
    QuantizeButton() : juce::Button ("Q") {}
    std::function<void()> onRightClick;
    juce::String label { "Q" };
    void paintButton (juce::Graphics&, bool over, bool down) override;
    void mouseUp (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu()) { if (onRightClick) onRightClick(); return; }
        juce::Button::mouseUp (e);
    }
    void mouseDown (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) juce::Button::mouseDown (e); }
};

/** Application bar: brand, a status capsule (audio · controller · DSP), the clock, and on the right
    the layout menus, the effects mode, VIDEO and AUTOMIX, REC, help and settings. */
class TopBar : public juce::Component
{
public:
    explicit TopBar (AudioEngine&);

    void refresh();
    void setControllerLibrary (const ControllerLibrary* lib) { controllerLib = lib; }

    std::function<void (int section)> onOpenSettings;   // SettingsPanel::Section: 0 general, 1 audio, 5 controllers, 6 info
    std::function<void()> onToggleRecord;
    std::function<void()> onToggleAutoMix;
    std::function<void()> onOpenFeedback;
    std::function<void(juce::Component&)> onOpenView;
    std::function<void(juce::Component&)> onOpenWindows;
    void setAutoMixState (bool panelOpen, bool running);
    std::function<void()> onToggleVideo;
    void setVideoState (bool panelOpen, bool outputOn);
    /** Effects workspace: 0 = BEAT FX (club mixer, one effect section), 1 = 3 FX per deck. */
    std::function<void (int)> onFxModeChange;
    void setFxModeVisible (bool visible)           { if (fxMode.isVisible() != visible) { fxMode.setVisible (visible); resized(); } }
    void setFxMode (int m)                         { fxMode.setSelected (m); }

    /** Where the clock goes: x of its centre in this bar (the mixer's centre). Negative = bar centre. */
    void setClockCentre (int x)                    { if (x != clockCentre) { clockCentre = x; resized(); repaint(); } }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    int clockCentre = -1;
    float vuL = 0.0f, vuR = 0.0f;
    double vuClipUntil = 0.0;
    AudioEngine& engine;
    StatusChip audio { "AUDIO" }, controllers { "CONTROLADOR" }, cpu { "DSP" };
    RecButton rec;
    QuantizeButton quantizeBtn;
    BarChip settings { {}, Icon::settings };
    BarChip viewBtn { "VISTA", Icon::layout, true };
    BarChip windowsBtn { "VENTANAS", Icon::windows, true };
    BarChip automixBtn { "AUTOMIX", Icon::automix };
    BarChip videoBtn { "VIDEO", Icon::video };
    Segmented fxMode { { "BEAT FX", "3 FX" } };
    BarChip helpBtn { {}, Icon::support };
    void showHelpMenu();
    juce::Rectangle<int> brandArea, statusBox, clockArea;
    juce::String clockText;
    const ControllerLibrary* controllerLib = nullptr;
    juce::String lastControllerText;
    int lastMidiCount = -1;
    juce::uint32 lastMidiPoll = 0;
};

} // namespace om
