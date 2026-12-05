#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Workspace.h"

namespace om
{

/** The main window's panels. The deck panels show deck 1 or 3 (left) and 2 or 4 (right). */
enum class PanelId { waveforms = 0, deckLeft, deckRight, mixer, deckFx, library, automix, count };

const char* panelName (PanelId);

/** A layout like Premiere's or OBS's: a tree of rows and columns whose leaves are panels.
    Every split has a handle between its children (drag to resize, double-click for the default size);
    panels can be moved next to another one (left, right, above, below) or swapped with it.

    Sizes along the parent's axis: `px` > 0 is a size the user set; `px` < 0 asks the window for the
    panel's natural size (mixer width, waveform height…); `px` == 0 shares what is left by `weight`. */
struct DockNode
{
    bool leaf = true;
    PanelId panel = PanelId::library;
    bool row = true;                        // split: children side by side (true) or stacked (false)
    std::vector<DockNode> children;

    int px = 0, defaultPx = 0;
    float weight = 1.0f, defaultWeight = 1.0f;
    int shown = 0;                          // size given by the last layout (along the parent's axis)

    static DockNode panelNode (PanelId p, int px = 0, float weight = 1.0f);
    static DockNode split (bool row, std::vector<DockNode> children, int px = 0, float weight = 1.0f);

    bool contains (PanelId) const;
    juce::var toVar() const;
    static DockNode fromVar (const juce::var&);
};

class DockLayout
{
public:
    /** What the window knows about each panel. */
    struct Host
    {
        std::function<bool (PanelId)> visible;
        std::function<juce::Point<int> (PanelId)> minimum;          // width, height
        std::function<int (PanelId, bool alongWidth)> natural;      // natural size for px < 0 (≤ 0: none)
    };

    struct Placed { PanelId panel; juce::Rectangle<int> bounds; };
    struct Handle
    {
        juce::Rectangle<int> bounds;
        bool vertical = false;              // a bar between side-by-side panels
        DockNode* parent = nullptr;
        int index = 0;                      // between visible children index and index + 1
    };

    static constexpr int gutter = 6;

    /** Places every visible panel inside `area`; also lists the handles between them. */
    static void layout (DockNode& root, juce::Rectangle<int> area, const Host&,
                        std::vector<Placed>& placed, std::vector<Handle>& handles);

    /** Drag a handle by `delta` pixels (the panels' minimum sizes hold). */
    static void drag (const Handle&, int delta, const Host&);
    /** Double-click on a handle: both neighbours take their default size again. */
    static void reset (const Handle&);

    enum class Zone { left, right, above, below, swap };
    /** Moves panel `what` next to `target` (or swaps them). False if nothing changed. */
    static bool move (DockNode& root, PanelId what, PanelId target, Zone);

    /** The built-in arrangements, one per view. */
    static DockNode preset (ViewLayout);
    /** The OpenMix view with VIDEO on (Mariano's arrangement): low waveforms, tall decks for the previews. */
    static DockNode videoPreset();

    static juce::Point<int> minimumOf (const DockNode&, const Host&);

private:
    static bool anyVisible (const DockNode&, const Host&);
    static void place (DockNode&, juce::Rectangle<int>, const Host&, std::vector<Placed>&, std::vector<Handle>&);
    static std::vector<DockNode*> visibleChildren (DockNode&, const Host&);
};

} // namespace om
