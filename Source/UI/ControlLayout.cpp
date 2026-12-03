#include "ControlLayout.h"

namespace om
{

ControlLayout& ControlLayout::get()
{
    static ControlLayout instance;
    return instance;
}

void ControlLayout::registerPanel (juce::Component& panel, const juce::String& kind)
{
    registered.erase (std::remove_if (registered.begin(), registered.end(),
                                      [] (const Registered& r) { return r.panel == nullptr; }), registered.end());
    for (auto& r : registered)
        if (r.panel.getComponent() == &panel) { r.kind = kind; return; }
    registered.push_back ({ juce::Component::SafePointer<juce::Component> (&panel), kind });
}

std::vector<ControlLayout::Registered> ControlLayout::panels() const
{
    std::vector<Registered> out;
    for (const auto& r : registered)
        if (r.panel != nullptr) out.push_back (r);
    return out;
}

juce::String ControlLayout::idOf (juce::Component& panel, juce::Component& control)
{
    if (control.getComponentID().isNotEmpty())
        return control.getComponentID();
    return "#" + juce::String (panel.getIndexOfChildComponent (&control));   // order of creation: stable
}

juce::String ControlLayout::nameOf (juce::Component& control)
{
    if (control.getTitle().isNotEmpty()) return control.getTitle();
    if (auto* b = dynamic_cast<juce::Button*> (&control); b != nullptr && b->getButtonText().trim().isNotEmpty())
        return b->getButtonText().trim();
    if (auto* t = dynamic_cast<juce::SettableTooltipClient*> (&control); t != nullptr && t->getTooltip().isNotEmpty())
        return t->getTooltip().upToFirstOccurrenceOf ("\n", false, false).upToFirstOccurrenceOf (" (", false, false)
                                  .upToFirstOccurrenceOf (":", false, false).substring (0, 28);
    if (auto* s = dynamic_cast<juce::Slider*> (&control); s != nullptr && s->getName().isNotEmpty())
        return s->getName();
    return control.getName().isNotEmpty() ? control.getName() : juce::String ("Control");
}

std::vector<juce::Component*> ControlLayout::controlsOf (juce::Component& panel)
{
    std::vector<juce::Component*> out;
    auto& self = get();
    juce::String kind;
    for (const auto& r : self.registered)
        if (r.panel.getComponent() == &panel) kind = r.kind;
    for (auto* c : panel.getChildren())
    {
        if (isFixed (*c)) continue;
        const auto* ov = self.find (kind, idOf (panel, *c));
        if ((c->isVisible() && ! c->getBounds().isEmpty()) || (ov != nullptr && ov->hidden))
            out.push_back (c);
    }
    return out;
}

void ControlLayout::apply (juce::Component& panel, const juce::String& kind)
{
    auto& self = get();
    self.registerPanel (panel, kind);
    const auto a = self.sets.find (self.current);
    if (a == self.sets.end()) return;
    const auto p = a->second.find (kind);
    if (p == a->second.end() || p->second.empty()) return;

    const auto area = panel.getLocalBounds().toFloat();
    if (area.isEmpty()) return;
    for (auto* c : panel.getChildren())
    {
        if (isFixed (*c)) continue;
        const auto it = p->second.find (idOf (panel, *c));
        if (it == p->second.end()) continue;
        if (it->second.hidden) { c->setVisible (false); continue; }
        if (it->second.frac.isEmpty()) continue;
        const auto& f = it->second.frac;
        c->setBounds (juce::Rectangle<float> (area.getX() + f.getX() * area.getWidth(), area.getY() + f.getY() * area.getHeight(),
                                              f.getWidth() * area.getWidth(), f.getHeight() * area.getHeight()).toNearestInt());
        c->setVisible (true);
    }
}

void ControlLayout::setArrangement (const juce::String& key)
{
    current = key;
}

const ControlLayout::Override* ControlLayout::find (const juce::String& kind, const juce::String& id) const
{
    const auto a = sets.find (current);
    if (a == sets.end()) return nullptr;
    const auto p = a->second.find (kind);
    if (p == a->second.end()) return nullptr;
    const auto o = p->second.find (id);
    return o == p->second.end() ? nullptr : &o->second;
}

void ControlLayout::set (const juce::String& kind, const juce::String& id, Override o)   { sets[current][kind][id] = o; }

void ControlLayout::reset (const juce::String& kind, const juce::String& id)
{
    if (auto a = sets.find (current); a != sets.end())
        if (auto p = a->second.find (kind); p != a->second.end())
            p->second.erase (id);
}

void ControlLayout::resetPanel (const juce::String& kind)
{
    if (auto a = sets.find (current); a != sets.end())
        a->second.erase (kind);
}

bool ControlLayout::hasChanges (const juce::String& kind) const
{
    const auto a = sets.find (current);
    if (a == sets.end()) return false;
    const auto p = a->second.find (kind);
    return p != a->second.end() && ! p->second.empty();
}

juce::var ControlLayout::toVar() const
{
    auto* root = new juce::DynamicObject();
    for (const auto& [key, arrangement] : sets)
    {
        auto* arr = new juce::DynamicObject();
        for (const auto& [kind, set] : arrangement)
        {
            if (set.empty()) continue;
            auto* panel = new juce::DynamicObject();
            for (const auto& [id, o] : set)
            {
                juce::Array<juce::var> v { o.frac.getX(), o.frac.getY(), o.frac.getWidth(), o.frac.getHeight(), o.hidden ? 1 : 0 };
                panel->setProperty (id, v);
            }
            arr->setProperty (kind, juce::var (panel));
        }
        root->setProperty (key, juce::var (arr));
    }
    return juce::var (root);
}

void ControlLayout::fromVar (const juce::var& v)
{
    sets.clear();
    const auto* root = v.getDynamicObject();
    if (root == nullptr) return;
    for (const auto& a : root->getProperties())
    {
        const auto* arr = a.value.getDynamicObject();
        if (arr == nullptr) continue;
        for (const auto& p : arr->getProperties())
        {
            const auto* panel = p.value.getDynamicObject();
            if (panel == nullptr) continue;
            for (const auto& c : panel->getProperties())
            {
                const auto* x = c.value.getArray();
                if (x == nullptr || x->size() < 5) continue;
                Override o;
                o.frac = { (float) (double) (*x)[0], (float) (double) (*x)[1], (float) (double) (*x)[2], (float) (double) (*x)[3] };
                o.hidden = (int) (*x)[4] != 0;
                sets[a.name.toString()][p.name.toString()][c.name.toString()] = o;
            }
        }
    }
}

} // namespace om
