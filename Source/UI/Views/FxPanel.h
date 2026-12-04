#pragma once

#include "../Components/Controls.h"
#include "../Workspace.h"
#include "../../Engine/AudioEngine.h"

namespace om
{

/** Three effect slots per deck: type (menu), ON, WET and a BPM-synced parameter. */
class FxPanel : public juce::Component
{
public:
    explicit FxPanel (AudioEngine&);
    void refresh();
    void setPresentation (ViewLayout, int centreWidth);
    /** The effect list of one deck's slot (also used by the FX rows inside the decks). */
    static void showTypeMenu (AudioEngine&, int deck, int slot, juce::Component* target, bool clubHeader = false);
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct Slot
    {
        int deck = 0, index = 0;
        Button type { "ECHO", Icon::chevronDown, Button::Style::standard };
        Button on { "ON" };
        Knob wet { "LEVEL", false }, param { "BEAT", false };
        juce::Rectangle<int> area;
        int lastType = -1;
    };

    void showTypeMenu (Slot&);
    void showSlotMenu (int side);
    /** One effect per deck at a time (with its FX n selector): the views that show it so, and any view
        whose row is too narrow for three readable effects per deck. */
    bool focused() const { return presentation == ViewLayout::virtualDj || presentation == ViewLayout::rekordbox || narrow; }
    bool narrow = false;

    AudioEngine& engine;
    std::vector<std::unique_ptr<Slot>> slots;       // every deck's; the two sides on screen are shown
    std::pair<int, int> shown { -1, -1 };
    std::array<juce::Rectangle<int>, 2> deckAreas;
    std::array<Button, 2> slotButtons;
    std::array<int, AudioEngine::numDecks> selectedSlots {};
    ViewLayout presentation = ViewLayout::openMix;
    int mixerGap = 0;
    int lastState = -1;
};

} // namespace om
