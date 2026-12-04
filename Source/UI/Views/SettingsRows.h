#pragma once

#include "../Components/Controls.h"

namespace om
{

/** On/off switch of the settings (a pill with a sliding knob). The row next to it says what it does. */
class Switch : public juce::ToggleButton
{
public:
    Switch() : juce::ToggleButton (juce::String()) {}
    void paintButton (juce::Graphics&, bool over, bool down) override;
};

/** A section in the left column of Configuración: icon and name, left aligned; the chosen one is tinted. */
class NavItem : public juce::Button
{
public:
    NavItem (const juce::String& name, Icon i) : juce::Button (name), icon (i) {}
    void paintButton (juce::Graphics&, bool over, bool down) override;
private:
    Icon icon;
};

/** One page of Configuración: a big title, then groups of rows inside rounded cards.
    Each row has a title, a grey explanation and its control on the right (or below it).
    Rows can be hidden by a search; the page then shows only what matches. */
class SettingsPage : public juce::Component
{
public:
    struct Row
    {
        juce::String title, desc, keys;                  // keys: extra words the search finds
        juce::Component* control = nullptr;
        int controlW = 0, controlH = 28;
        bool below = false;                              // control under the text, not at the right
        std::function<juce::String()> dynDesc;           // explanation that changes (summary, profile…)
        std::function<juce::String()> value;             // read-only value at the right (Información)
        std::function<juce::Colour()> valueColour;
        bool visible = true;
        juce::Rectangle<int> bounds;
    };
    struct Group
    {
        juce::String title;
        std::vector<Row> rows;
        bool visible = true;
        juce::Rectangle<int> bounds;                      // the card
    };

    SettingsPage (juce::String title, juce::String subtitle, Icon);

    Group& group (const juce::String& title);
    Row& row (const juce::String& title, const juce::String& desc, juce::Component* control = nullptr, int controlW = 0, int controlH = 28);

    /** Lays the page out for this width; returns its height. */
    int layout (int width);
    /** Accent- and case-insensitive; empty shows everything. Returns how many rows match. */
    int setFilter (const juce::String&);
    /** In search results the title is smaller and the subtitle hidden. */
    void setCompactHeading (bool c)                     { compactHeading = c; }

    const juce::String& getTitle() const noexcept       { return title; }
    static juce::String fold (const juce::String&);

    void paint (juce::Graphics&) override;
    void resized() override                             { layout (getWidth()); }

private:
    juce::String descOf (const Row& r) const            { return r.dynDesc ? r.dynDesc() : r.desc; }
    int textHeight (const juce::String&, const juce::Font&, int width) const;

    juce::String title, subtitle;
    Icon icon;
    std::vector<Group> groups;
    bool compactHeading = false;
    int headingH = 0;
};

} // namespace om
