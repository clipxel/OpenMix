#include "DockLayout.h"

namespace om
{

const char* panelName (PanelId p)
{
    switch (p)
    {
        case PanelId::waveforms: return "Ondas";
        case PanelId::deckLeft:  return "Deck 1 / 3";
        case PanelId::deckRight: return "Deck 2 / 4";
        case PanelId::mixer:     return "Mixer";
        case PanelId::deckFx:    return "Efectos por deck";
        case PanelId::library:   return "Biblioteca";
        case PanelId::automix:   return "AutoMix";
        case PanelId::count:     break;
    }
    return "";
}

//==============================================================================
DockNode DockNode::panelNode (PanelId p, int px, float weight)
{
    DockNode n;
    n.leaf = true;
    n.panel = p;
    n.px = n.defaultPx = px;
    n.weight = n.defaultWeight = weight;
    return n;
}

DockNode DockNode::split (bool isRow, std::vector<DockNode> kids, int px, float weight)
{
    DockNode n;
    n.leaf = false;
    n.row = isRow;
    n.children = std::move (kids);
    n.px = n.defaultPx = px;
    n.weight = n.defaultWeight = weight;
    return n;
}

bool DockNode::contains (PanelId p) const
{
    if (leaf) return panel == p;
    for (const auto& c : children)
        if (c.contains (p)) return true;
    return false;
}

juce::var DockNode::toVar() const
{
    auto o = std::make_unique<juce::DynamicObject>();
    o->setProperty ("px", px);
    o->setProperty ("dpx", defaultPx);
    o->setProperty ("w", weight);
    o->setProperty ("dw", defaultWeight);
    if (leaf)
        o->setProperty ("panel", (int) panel);
    else
    {
        o->setProperty ("row", row);
        juce::Array<juce::var> kids;
        for (const auto& c : children) kids.add (c.toVar());
        o->setProperty ("children", kids);
    }
    return juce::var (o.release());
}

DockNode DockNode::fromVar (const juce::var& v)
{
    DockNode n;
    n.px = (int) v.getProperty ("px", 0);
    n.defaultPx = (int) v.getProperty ("dpx", n.px);
    n.weight = juce::jmax (0.01f, (float) (double) v.getProperty ("w", 1.0));
    n.defaultWeight = juce::jmax (0.01f, (float) (double) v.getProperty ("dw", 1.0));
    if (v.hasProperty ("panel"))
    {
        n.leaf = true;
        n.panel = (PanelId) juce::jlimit (0, (int) PanelId::count - 1, (int) v["panel"]);
    }
    else
    {
        n.leaf = false;
        n.row = (bool) v.getProperty ("row", true);
        if (auto* kids = v["children"].getArray())
            for (const auto& k : *kids)
                n.children.push_back (fromVar (k));
    }
    return n;
}

//==============================================================================
bool DockLayout::anyVisible (const DockNode& n, const Host& host)
{
    if (n.leaf) return host.visible (n.panel);
    for (const auto& c : n.children)
        if (anyVisible (c, host)) return true;
    return false;
}

std::vector<DockNode*> DockLayout::visibleChildren (DockNode& n, const Host& host)
{
    std::vector<DockNode*> out;
    for (auto& c : n.children)
        if (anyVisible (c, host)) out.push_back (&c);
    return out;
}

juce::Point<int> DockLayout::minimumOf (const DockNode& n, const Host& host)
{
    if (n.leaf) return host.minimum (n.panel);
    juce::Point<int> m;
    int count = 0;
    for (const auto& c : n.children)
    {
        if (! anyVisible (c, host)) continue;
        const auto cm = minimumOf (c, host);
        if (n.row) { m.x += cm.x; m.y = juce::jmax (m.y, cm.y); }
        else       { m.y += cm.y; m.x = juce::jmax (m.x, cm.x); }
        ++count;
    }
    if (count > 1) (n.row ? m.x : m.y) += gutter * (count - 1);
    return m;
}

namespace
{
    /** Natural size along the width (or height): a panel's own; a split's from its panels. */
    int naturalOf (const DockNode& n, bool alongWidth, const DockLayout::Host& host)
    {
        if (n.leaf) return host.natural (n.panel, alongWidth);
        int sum = 0, best = 0, count = 0;
        for (const auto& c : n.children)
        {
            const int v = naturalOf (c, alongWidth, host);
            if (v <= 0) { if (n.row == alongWidth) return 0; continue; }   // a flexible part: no natural size
            sum += v; best = juce::jmax (best, v); ++count;
        }
        if (count == 0) return 0;
        return n.row == alongWidth ? sum + DockLayout::gutter * (count - 1) : best;
    }

    /** Size the node asks for along its parent's axis, or 0 when it shares the rest. */
    int wanted (const DockNode& n, bool alongWidth, const DockLayout::Host& host)
    {
        if (n.px > 0) return n.px;
        if (n.px < 0) return juce::jmax (0, naturalOf (n, alongWidth, host));
        return 0;
    }
}

void DockLayout::place (DockNode& node, juce::Rectangle<int> area, const Host& host,
                        std::vector<Placed>& placed, std::vector<Handle>& handles)
{
    if (node.leaf)
    {
        placed.push_back ({ node.panel, area });
        return;
    }

    auto kids = visibleChildren (node, host);
    const int n = (int) kids.size();
    if (n == 0) return;
    if (n == 1)
    {
        kids[0]->shown = node.row ? area.getWidth() : area.getHeight();
        place (*kids[0], area, host, placed, handles);
        return;
    }

    const bool alongWidth = node.row;
    const int avail = juce::jmax (0, (alongWidth ? area.getWidth() : area.getHeight()) - gutter * (n - 1));

    std::vector<int> size ((size_t) n, 0), mins ((size_t) n, 0);
    std::vector<bool> flex ((size_t) n, false);
    int fixedSum = 0, flexCount = 0;
    for (int i = 0; i < n; ++i)
    {
        const auto m = minimumOf (*kids[(size_t) i], host);
        mins[(size_t) i] = alongWidth ? m.x : m.y;
        const int w = wanted (*kids[(size_t) i], alongWidth, host);
        if (w > 0) { size[(size_t) i] = juce::jmax (w, mins[(size_t) i]); fixedSum += size[(size_t) i]; }
        else       { flex[(size_t) i] = true; ++flexCount; }
    }
    if (flexCount == 0)
    {
        // Everything has a size: the last panel takes what is left (or gives back what is missing).
        flex[(size_t) n - 1] = true;
        fixedSum -= size[(size_t) n - 1];
        flexCount = 1;
    }

    // What the flexible panels need at least; the sized ones shrink toward their minimum to make room.
    int flexMin = 0;
    for (int i = 0; i < n; ++i) if (flex[(size_t) i]) flexMin += mins[(size_t) i];
    int rest = avail - fixedSum;
    if (rest < flexMin)
    {
        int deficit = flexMin - rest, give = 0;
        for (int i = 0; i < n; ++i) if (! flex[(size_t) i]) give += size[(size_t) i] - mins[(size_t) i];
        if (give > 0)
            for (int i = 0; i < n && deficit > 0; ++i)
                if (! flex[(size_t) i])
                {
                    const int room = size[(size_t) i] - mins[(size_t) i];
                    const int take = juce::jmin (room, (int) std::ceil ((double) (flexMin - rest) * room / give));
                    const int t = juce::jmin (take, deficit);
                    size[(size_t) i] -= t;
                    deficit -= t;
                }
        fixedSum = 0;
        for (int i = 0; i < n; ++i) if (! flex[(size_t) i]) fixedSum += size[(size_t) i];
        rest = avail - fixedSum;
    }

    // Flexible panels share the rest by weight, never below their minimum.
    std::vector<bool> done ((size_t) n, false);
    for (bool changed = true; changed;)
    {
        changed = false;
        float total = 0.0f;
        for (int i = 0; i < n; ++i) if (flex[(size_t) i] && ! done[(size_t) i]) total += kids[(size_t) i]->weight;
        if (total <= 0.0f) break;
        for (int i = 0; i < n; ++i)
            if (flex[(size_t) i] && ! done[(size_t) i])
            {
                const int share = (int) ((float) rest * kids[(size_t) i]->weight / total);
                if (share < mins[(size_t) i])
                {
                    size[(size_t) i] = mins[(size_t) i];
                    rest -= mins[(size_t) i];
                    done[(size_t) i] = true;
                    changed = true;
                }
            }
    }
    {
        float total = 0.0f;
        int lastFlex = -1;
        for (int i = 0; i < n; ++i)
            if (flex[(size_t) i] && ! done[(size_t) i]) { total += kids[(size_t) i]->weight; lastFlex = i; }
        int given = 0;
        for (int i = 0; i < n; ++i)
            if (flex[(size_t) i] && ! done[(size_t) i])
            {
                size[(size_t) i] = i == lastFlex ? juce::jmax (0, rest - given)
                                                 : (int) ((float) rest * kids[(size_t) i]->weight / juce::jmax (0.001f, total));
                given += size[(size_t) i];
            }
    }

    auto r = area;
    for (int i = 0; i < n; ++i)
    {
        auto* kid = kids[(size_t) i];
        const int s = i == n - 1 ? (alongWidth ? r.getWidth() : r.getHeight()) : size[(size_t) i];
        kid->shown = s;
        const auto cell = alongWidth ? r.removeFromLeft (s) : r.removeFromTop (s);
        place (*kid, cell, host, placed, handles);
        if (i < n - 1)
        {
            const auto bar = alongWidth ? r.removeFromLeft (gutter) : r.removeFromTop (gutter);
            handles.push_back ({ bar, alongWidth, &node, i });
        }
    }
}

void DockLayout::layout (DockNode& root, juce::Rectangle<int> area, const Host& host,
                         std::vector<Placed>& placed, std::vector<Handle>& handles)
{
    placed.clear();
    handles.clear();
    root.shown = area.getHeight();
    place (root, area, host, placed, handles);
}

void DockLayout::drag (const Handle& h, int delta, const Host& host)
{
    if (h.parent == nullptr) return;
    auto kids = visibleChildren (*h.parent, host);
    if (h.index + 1 >= (int) kids.size()) return;
    auto& a = *kids[(size_t) h.index];
    auto& b = *kids[(size_t) h.index + 1];
    const bool alongWidth = h.parent->row;
    const int minA = alongWidth ? minimumOf (a, host).x : minimumOf (a, host).y;
    const int minB = alongWidth ? minimumOf (b, host).x : minimumOf (b, host).y;
    delta = juce::jlimit (minA - a.shown, b.shown - minB, delta);
    if (delta == 0) return;

    const bool aFixed = wanted (a, alongWidth, host) > 0;
    const bool bFixed = wanted (b, alongWidth, host) > 0;
    if (! aFixed || ! bFixed)
        for (auto* k : kids)
            if (wanted (*k, alongWidth, host) <= 0)
                k->weight = (float) juce::jmax (1, k->shown);    // weights in pixels: what is on screen stays
    if (aFixed) a.px = a.shown + delta; else a.weight += (float) delta;
    if (bFixed) b.px = b.shown - delta; else b.weight -= (float) delta;
    a.weight = juce::jmax (1.0f, a.weight);
    b.weight = juce::jmax (1.0f, b.weight);
}

void DockLayout::reset (const Handle& h)
{
    if (h.parent == nullptr) return;
    for (auto& k : h.parent->children)
    {
        k.px = k.defaultPx;
        k.weight = k.defaultWeight;
    }
}

//==============================================================================
namespace
{
    DockNode* findLeaf (DockNode& n, PanelId p, DockNode** parent = nullptr, int* index = nullptr, DockNode* up = nullptr, int at = -1)
    {
        if (n.leaf)
        {
            if (n.panel != p) return nullptr;
            if (parent != nullptr) *parent = up;
            if (index != nullptr) *index = at;
            return &n;
        }
        for (int i = 0; i < (int) n.children.size(); ++i)
            if (auto* f = findLeaf (n.children[(size_t) i], p, parent, index, &n, i))
                return f;
        return nullptr;
    }

    /** Splits left with one child become that child (keeping the split's own size). */
    void tidy (DockNode& n)
    {
        if (n.leaf) return;
        for (auto& c : n.children) tidy (c);
        n.children.erase (std::remove_if (n.children.begin(), n.children.end(),
                                          [] (const DockNode& c) { return ! c.leaf && c.children.empty(); }),
                          n.children.end());
        if (n.children.size() == 1)
        {
            const int px = n.px, dpx = n.defaultPx;
            const float w = n.weight, dw = n.defaultWeight;
            DockNode only = n.children[0];
            n = only;
            n.px = px; n.defaultPx = dpx; n.weight = w; n.defaultWeight = dw;
        }
    }

    void sizeForNewPlace (DockNode& leafNode)
    {
        leafNode.px = leafNode.defaultPx < 0 ? -1 : 0;
        leafNode.weight = leafNode.defaultWeight = 1.0f;
    }
}

bool DockLayout::move (DockNode& root, PanelId what, PanelId target, Zone zone)
{
    if (what == target) return false;
    DockNode* pa = nullptr; int ia = -1;
    DockNode* pb = nullptr; int ib = -1;
    auto* a = findLeaf (root, what, &pa, &ia);
    auto* b = findLeaf (root, target, &pb, &ib);
    if (a == nullptr || b == nullptr || pa == nullptr) return false;

    if (zone == Zone::swap)
    {
        std::swap (a->panel, b->panel);
        return true;
    }

    // Take the panel out, then put it beside the target.
    DockNode moving = *a;
    pa->children.erase (pa->children.begin() + ia);
    tidy (root);
    sizeForNewPlace (moving);

    b = findLeaf (root, target, &pb, &ib);
    if (b == nullptr) return false;
    const bool wantRow = zone == Zone::left || zone == Zone::right;
    const bool before = zone == Zone::left || zone == Zone::above;

    if (pb != nullptr && pb->row == wantRow)
    {
        // Same direction as the target's split: one more panel in it, with an average share.
        float avg = 0.0f; int count = 0;
        for (const auto& c : pb->children) if (c.px == 0) { avg += c.weight; ++count; }
        moving.weight = count > 0 ? avg / (float) count : 1.0f;
        pb->children.insert (pb->children.begin() + (before ? ib : ib + 1), moving);
    }
    else
    {
        // The target becomes a split of the two, in the requested direction, keeping its place and size.
        DockNode stay = *b;
        const int px = stay.px, dpx = stay.defaultPx;
        const float w = stay.weight, dw = stay.defaultWeight;
        sizeForNewPlace (stay);
        std::vector<DockNode> kids;
        if (before) { kids.push_back (moving); kids.push_back (stay); }
        else        { kids.push_back (stay); kids.push_back (moving); }
        *b = DockNode::split (wantRow, std::move (kids));
        b->px = px; b->defaultPx = dpx; b->weight = w; b->defaultWeight = dw;
    }
    return true;
}

//==============================================================================
DockNode DockLayout::videoPreset()
{
    // Mariano's arrangement (5/12/2026): low waveforms, tall decks (room for the video previews,
    // 519 : 371 against the browser), the effects row under the decks.
    auto tree = preset (ViewLayout::virtualDj);
    if (tree.children.size() >= 3)
    {
        auto& w = tree.children[0];
        w.px = w.defaultPx = 84;
        auto& d = tree.children[1];
        d.weight = d.defaultWeight = 0.5375f * 519.0f / 371.0f;
    }
    return tree;
}

DockNode DockLayout::preset (ViewLayout view)
{
    using P = PanelId;
    auto deckRow = [] (std::vector<DockNode> middle)
    {
        std::vector<DockNode> kids;
        kids.push_back (DockNode::panelNode (P::deckLeft, 0, 1.0f));
        for (auto& m : middle) kids.push_back (std::move (m));
        kids.push_back (DockNode::panelNode (P::deckRight, 0, 1.0f));
        return DockNode::split (true, std::move (kids), 0, 0.4625f);
    };
    auto libraryRow = []
    {
        return DockNode::split (true, { DockNode::panelNode (P::library, 0, 1.0f), DockNode::panelNode (P::automix, -1) },
                                0, 0.5375f);
    };

    std::vector<DockNode> column;
    switch (view)
    {
        case ViewLayout::virtualDj:
        {
            // VirtualDJ: compact decks, a large browser.
            column.push_back (DockNode::panelNode (P::waveforms, -1));
            auto decks = deckRow ({ DockNode::panelNode (P::mixer, -1) });
            decks.weight = decks.defaultWeight = 0.36f;
            column.push_back (std::move (decks));
            column.push_back (DockNode::panelNode (P::deckFx, -1));
            break;
        }
        case ViewLayout::serato:
            // The waveforms sit between the decks, above the mixer.
            column.push_back (DockNode::panelNode (P::deckFx, -1));
            column.push_back (deckRow ({ DockNode::split (false, { DockNode::panelNode (P::waveforms, -1),
                                                                   DockNode::panelNode (P::mixer, 0, 1.0f) }, -1) }));
            break;
        case ViewLayout::openMix:
        case ViewLayout::rekordbox:
        case ViewLayout::traktor:
            column.push_back (DockNode::panelNode (P::waveforms, -1));
            column.push_back (DockNode::panelNode (P::deckFx, -1));
            column.push_back (deckRow ({ DockNode::panelNode (P::mixer, -1) }));
            break;
    }
    column.push_back (libraryRow());
    return DockNode::split (false, std::move (column));
}

} // namespace om
