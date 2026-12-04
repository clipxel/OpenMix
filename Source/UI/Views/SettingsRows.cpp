#include "SettingsRows.h"

namespace om
{
namespace
{
    constexpr int padX = 18, padY = 13, gap = 20, groupTitleH = 26, rowMinH = 58;
    juce::Font titleFont()   { return font (Type::body, Weight::semibold).withHeight (14.0f); }
    juce::Font descFont()    { return font (Type::body).withHeight (12.5f); }

    juce::String upper (const juce::String& s)
    {
        auto t = s.toUpperCase();
        static const char* lo[] = { "á", "é", "í", "ó", "ú", "ñ" };
        static const char* up[] = { "Á", "É", "Í", "Ó", "Ú", "Ñ" };
        for (size_t i = 0; i < std::size (lo); ++i)
            t = t.replace (juce::String::fromUTF8 (lo[i]), juce::String::fromUTF8 (up[i]));
        return t;
    }

    void drawWrapped (juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, const juce::Font& f, juce::Colour c)
    {
        juce::AttributedString a;
        a.append (s, f, c);
        a.setWordWrap (juce::AttributedString::byWord);
        juce::TextLayout tl;
        tl.createLayout (a, (float) r.getWidth());
        tl.draw (g, r.toFloat().withHeight (juce::jmax ((float) r.getHeight(), tl.getHeight())));
    }
}

//==============================================================================
void Switch::paintButton (juce::Graphics& g, bool over, bool)
{
    auto r = getLocalBounds().toFloat().withSizeKeepingCentre (40.0f, 22.0f);
    const bool on = getToggleState();
    const float a = isEnabled() ? 1.0f : 0.4f;
    g.setColour ((on ? accent() : colour (over ? Col::bgControlHover : Col::bgControl)).withMultipliedAlpha (a));
    g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
    if (! on)
    {
        g.setColour (colour (Col::lineStrong).withMultipliedAlpha (a));
        g.drawRoundedRectangle (r.reduced (0.5f), r.getHeight() * 0.5f, 1.0f);
    }
    const float d = r.getHeight() - 6.0f;
    auto knob = juce::Rectangle<float> (d, d).withCentre ({ on ? r.getRight() - 3.0f - d * 0.5f : r.getX() + 3.0f + d * 0.5f, r.getCentreY() });
    g.setColour (juce::Colours::black.withAlpha (0.25f * a));
    g.fillEllipse (knob.translated (0.0f, 1.0f));
    g.setColour ((on ? juce::Colours::white : colour (Col::textSecondary)).withMultipliedAlpha (a));
    g.fillEllipse (knob);
}

//==============================================================================
void NavItem::paintButton (juce::Graphics& g, bool over, bool)
{
    auto r = getLocalBounds().toFloat();
    const bool on = getToggleState();
    if (on || over)
    {
        g.setColour (on ? accent().withAlpha (0.16f) : colour (Col::bgControl).withAlpha (0.6f));
        g.fillRoundedRectangle (r, 8.0f);
    }
    r.removeFromLeft (12.0f);
    Icons::draw (g, icon, r.removeFromLeft (18.0f).withSizeKeepingCentre (17, 17), on ? accent() : colour (Col::textSecondary), 1.6f);
    r.removeFromLeft (12.0f);
    Text::draw (g, getButtonText(), r, font (Type::body, on ? Weight::semibold : Weight::medium).withHeight (14.0f),
                on ? colour (Col::textPrimary) : colour (Col::textSecondary));
}

//==============================================================================
SettingsPage::SettingsPage (juce::String t, juce::String s, Icon i) : title (std::move (t)), subtitle (std::move (s)), icon (i) {}

SettingsPage::Group& SettingsPage::group (const juce::String& t)
{
    groups.push_back ({});
    groups.back().title = t;
    return groups.back();
}

SettingsPage::Row& SettingsPage::row (const juce::String& t, const juce::String& d, juce::Component* c, int w, int h)
{
    if (groups.empty()) group ({});
    auto& rows = groups.back().rows;
    rows.push_back ({});
    auto& r = rows.back();
    r.title = t; r.desc = d; r.control = c; r.controlW = w; r.controlH = h;
    if (c != nullptr) addAndMakeVisible (*c);
    return r;
}

juce::String SettingsPage::fold (const juce::String& s)
{
    auto t = s.toLowerCase();
    static const char* from[] = { "á", "é", "í", "ó", "ú", "ü", "ñ", "à", "è", "ì", "ò", "ù" };
    static const char* to[]   = { "a", "e", "i", "o", "u", "u", "n", "a", "e", "i", "o", "u" };
    for (size_t i = 0; i < std::size (from); ++i)
        t = t.replace (juce::String::fromUTF8 (from[i]), to[i]);
    return t;
}

int SettingsPage::setFilter (const juce::String& text)
{
    const auto words = juce::StringArray::fromTokens (fold (text.trim()), " ", "");
    int n = 0;
    for (auto& g : groups)
    {
        g.visible = false;
        for (auto& r : g.rows)
        {
            const auto hay = fold (title + " " + g.title + " " + r.title + " " + descOf (r) + " " + r.keys);
            r.visible = true;
            for (auto& w : words)
                if (w.isNotEmpty() && ! hay.contains (w)) { r.visible = false; break; }
            if (r.visible) { g.visible = true; ++n; }
            if (r.control != nullptr) r.control->setVisible (r.visible);
        }
    }
    return n;
}

int SettingsPage::textHeight (const juce::String& s, const juce::Font& f, int width) const
{
    if (s.isEmpty() || width <= 0) return 0;
    juce::AttributedString a;
    a.append (s, f, juce::Colours::white);
    a.setWordWrap (juce::AttributedString::byWord);
    juce::TextLayout tl;
    tl.createLayout (a, (float) width);
    return (int) std::ceil (tl.getHeight());
}

int SettingsPage::layout (int width)
{
    int y = 0;
    headingH = compactHeading ? 34 : 34 + (subtitle.isNotEmpty() ? textHeight (subtitle, descFont().withHeight (13.0f), width) + 6 : 0) + 18;
    y += headingH;

    for (auto& g : groups)
    {
        if (! g.visible) continue;
        if (g.title.isNotEmpty()) y += groupTitleH;
        const int cardTop = y;
        for (auto& r : g.rows)
        {
            if (! r.visible) continue;
            const int inner = width - 2 * padX;
            const bool right = r.control != nullptr && ! r.below;
            const int valueW = r.value ? juce::jmin (inner / 2 + 60, inner - 180) : 0;
            const int textW = inner - (right ? r.controlW + 20 : 0) - (valueW > 0 ? valueW + 16 : 0);
            int h = padY;
            h += textHeight (r.title, titleFont(), textW);
            const auto d = descOf (r);
            if (d.isNotEmpty()) h += 3 + textHeight (d, descFont(), textW);
            if (r.below && r.control != nullptr) h += 10 + r.controlH;
            h += padY;
            h = juce::jmax (r.value ? 40 : rowMinH, h);
            r.bounds = { 0, y, width, h };
            if (r.control != nullptr)
            {
                if (r.below)
                    r.control->setBounds (padX, y + h - padY - r.controlH, juce::jmin (r.controlW > 0 ? r.controlW : inner, inner), r.controlH);
                else
                    r.control->setBounds (width - padX - r.controlW, y + (h - r.controlH) / 2, r.controlW, r.controlH);
            }
            y += h;
        }
        g.bounds = { 0, cardTop, width, y - cardTop };
        y += gap;
    }
    return y;
}

void SettingsPage::paint (juce::Graphics& g)
{
    const int width = getWidth();
    // Heading: icon, title, explanation.
    {
        auto h = juce::Rectangle<int> (0, 0, width, headingH);
        auto line = h.removeFromTop (34).toFloat();
        const float isz = compactHeading ? 16.0f : 22.0f;
        Icons::draw (g, icon, line.removeFromLeft (isz).withSizeKeepingCentre (isz, isz), accent(), compactHeading ? 1.5f : 1.8f);
        line.removeFromLeft (10.0f);
        Text::draw (g, title, line, font (Type::display, Weight::bold).withHeight (compactHeading ? 17.0f : 24.0f), colour (Col::textPrimary));
        if (! compactHeading && subtitle.isNotEmpty())
        {
            h.removeFromTop (6);
            drawWrapped (g, subtitle, h, descFont().withHeight (13.0f), colour (Col::textSecondary));
        }
    }

    for (auto& gr : groups)
    {
        if (! gr.visible) continue;
        if (gr.title.isNotEmpty())
            Text::draw (g, upper (gr.title), gr.bounds.toFloat().withY ((float) gr.bounds.getY() - groupTitleH).withHeight ((float) groupTitleH - 6.0f)
                                                    .withTrimmedLeft (4.0f),
                        font (Type::label, Weight::semibold), colour (Col::textTertiary), juce::Justification::bottomLeft);
        auto card = gr.bounds.toFloat();
        g.setColour (colour (Col::bgRaised));
        g.fillRoundedRectangle (card, 10.0f);
        g.setColour (colour (Col::line));
        g.drawRoundedRectangle (card.reduced (0.5f), 10.0f, 1.0f);

        bool first = true;
        for (auto& r : gr.rows)
        {
            if (! r.visible) continue;
            if (! first)
            {
                g.setColour (colour (Col::line).withAlpha (0.7f));
                g.fillRect (padX, r.bounds.getY(), width - 2 * padX, 1);
            }
            first = false;

            const int inner = width - 2 * padX;
            const bool right = r.control != nullptr && ! r.below;
            const int valueW = r.value ? juce::jmin (inner / 2 + 60, inner - 180) : 0;
            const int textW = inner - (right ? r.controlW + 20 : 0) - (valueW > 0 ? valueW + 16 : 0);
            const auto d = descOf (r);
            const int th = textHeight (r.title, titleFont(), textW), dh = d.isNotEmpty() ? 3 + textHeight (d, descFont(), textW) : 0;
            const int blockH = th + dh + (r.below && r.control != nullptr ? 10 + r.controlH : 0);
            int y = r.below ? r.bounds.getY() + padY : r.bounds.getY() + (r.bounds.getHeight() - blockH) / 2;

            const bool enabled = r.control == nullptr || r.control->isEnabled() || r.below;
            drawWrapped (g, r.title, { padX, y, textW, th }, titleFont(), colour (enabled ? Col::textPrimary : Col::textTertiary));
            y += th + 3;
            if (d.isNotEmpty())
                drawWrapped (g, d, { padX, y, textW, dh }, descFont(), colour (Col::textSecondary).withAlpha (0.8f));
            if (r.value)
            {
                auto vr = juce::Rectangle<int> (width - padX - valueW, r.bounds.getY(), valueW, r.bounds.getHeight()).toFloat();
                Text::drawTabular (g, r.value(), vr, font (Type::body, Weight::medium).withHeight (13.0f),
                                   r.valueColour ? r.valueColour() : colour (Col::textSecondary), juce::Justification::centredRight);
            }
        }
    }
}

} // namespace om
