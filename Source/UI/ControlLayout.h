#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <map>

namespace om
{

/** Modo editor, controls: every control inside a panel (PLAY, CUE, REV, a knob, a pad…) can be moved,
    resized or hidden by the DJ. Each panel lays itself out as always and then calls `apply`, which
    puts the controls the DJ changed where they were left. Positions are kept as fractions of the panel,
    so they follow the panel when it grows or shrinks. Panels of the same kind share them (both decks).

    One set per arrangement (a built-in view or a saved one), chosen with `setArrangement`. */
class ControlLayout
{
public:
    struct Override
    {
        juce::Rectangle<float> frac;     // x, y, w, h as fractions of the panel (empty: keeps its place)
        bool hidden = false;
    };
    using PanelSet = std::map<juce::String, Override>;                 // control id → override
    using Arrangement = std::map<juce::String, PanelSet>;              // panel kind → its controls

    static ControlLayout& get();

    /** At the top of a panel's resized(): applies the DJ's changes when it returns (early returns too). */
    struct Scope
    {
        Scope (juce::Component& p, const char* k) : panel (p), kind (k) {}
        ~Scope() { apply (panel, kind); }
        juce::Component& panel;
        const char* kind;
    };

    /** Call at the end of a panel's resized(): registers it and applies the DJ's changes. */
    static void apply (juce::Component& panel, const juce::String& kind);

    /** Parts that must keep the panel's own layout (the two waveform lanes, which have to line up):
        the editor does not offer them and saved changes are ignored. */
    static void setFixed (juce::Component& c)                       { c.getProperties().set ("omLayoutFixed", true); }
    static bool isFixed (const juce::Component& c)                  { return (bool) c.getProperties()["omLayoutFixed"]; }

    /** The controls of a panel that the editor offers (visible ones, and those the DJ hid). */
    static std::vector<juce::Component*> controlsOf (juce::Component& panel);
    static juce::String idOf (juce::Component& panel, juce::Component& control);
    static juce::String nameOf (juce::Component& control);

    struct Registered { juce::Component::SafePointer<juce::Component> panel; juce::String kind; };
    std::vector<Registered> panels() const;

    void setArrangement (const juce::String& key);
    const juce::String& arrangement() const noexcept                { return current; }
    void copyArrangement (const juce::String& from, const juce::String& to)  { sets[to] = sets[from]; }
    void eraseArrangement (const juce::String& key)                 { sets.erase (key); }

    const Override* find (const juce::String& kind, const juce::String& id) const;
    void set (const juce::String& kind, const juce::String& id, Override);
    void reset (const juce::String& kind, const juce::String& id);
    void resetPanel (const juce::String& kind);
    void resetArrangement()                                         { sets.erase (current); }
    bool hasChanges (const juce::String& kind) const;

    juce::var toVar() const;
    void fromVar (const juce::var&);

    static constexpr int grid = 8;                                  // px: the editor snaps to it

private:
    void registerPanel (juce::Component&, const juce::String& kind);

    std::map<juce::String, Arrangement> sets;
    juce::String current { "OpenMix" };
    std::vector<Registered> registered;
};

} // namespace om
