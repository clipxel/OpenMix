#include "NoticeCard.h"

namespace om
{
namespace
{
    const juce::Colour brand (0xff98c9e4);           // the light blue of the OpenMix mark
    constexpr int cardWidth = 540, pad = 32, bannerH = 168, buttonH = 40;
    constexpr double bpm = 124.0;                     // the logo pulses like a track

    juce::Font big (float h, bool bold = true)        { return font (Type::display, bold ? Weight::bold : Weight::regular).withHeight (h); }
    juce::Font text (float h, Weight w = Weight::regular) { return font (Type::body, w).withHeight (h); }

    juce::String sizeText (juce::int64 bytes)
    {
        if (bytes <= 0) return {};
        return juce::String ((double) bytes / 1.0e6, bytes < 10'000'000 ? 1 : 0) + " MB";
    }
}

NoticeCard::NoticeCard()
{
    started = juce::Time::getMillisecondCounterHiRes();
    for (auto* b : { &primary, &secondary })
    {
        b->setMouseCursor (juce::MouseCursor::PointingHandCursor);
        addChildComponent (*b);
    }
    primary.onClick = [this] { if (onButton) onButton (0); };
    secondary.onClick = [this] { if (onButton) onButton (1); };
    setWantsKeyboardFocus (true);
    startTimerHz (60);
}

NoticeCard::~NoticeCard() { stopTimer(); }

void NoticeButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    auto b = getLocalBounds().toFloat().reduced (0.5f);
    const float r = b.getHeight() * 0.5f;
    if (filled)
    {
        auto top = brand.brighter (over ? 0.25f : 0.12f), bottom = brand.darker (down ? 0.25f : 0.05f);
        g.setGradientFill (juce::ColourGradient (top, b.getTopLeft(), bottom, b.getBottomLeft(), false));
        g.fillRoundedRectangle (b, r);
    }
    else
    {
        g.setColour (juce::Colours::white.withAlpha (over ? 0.10f : 0.05f));
        g.fillRoundedRectangle (b, r);
        g.setColour (juce::Colours::white.withAlpha (0.14f));
        g.drawRoundedRectangle (b, r, 1.0f);
    }
    Text::draw (g, getButtonText(), b, font (Type::body, Weight::bold).withHeight (14.5f),
                filled ? juce::Colour (0xff0f1a22) : colour (Col::textPrimary), juce::Justification::centred);
}

double NoticeCard::now() const
{
    return frozen >= 0.0 ? frozen : (juce::Time::getMillisecondCounterHiRes() - started) / 1000.0;
}

void NoticeCard::timerCallback()
{
    if (progress >= 0.0) shownProgress += (progress - shownProgress) * 0.15;
    repaint (card.expanded (16));
}

void NoticeCard::setVersions (const juce::String& from, const juce::String& to, juce::int64 bytes)
{
    fromVersion = from; toVersion = to; downloadBytes = bytes;
    refresh();
}

void NoticeCard::setPoints (const juce::String& heading, std::vector<Point> p)
{
    pointsHeading = heading; points = std::move (p);
    refresh();
}

void NoticeCard::setStats (std::vector<Stat> s)                { stats = std::move (s); refresh(); }

void NoticeCard::setProfiles (const juce::StringArray& names, int chosen, const juce::String& e)
{
    profiles = names; chosenProfile = chosen; explanation = e;
    refresh();
}

void NoticeCard::setButtons (const juce::String& p, const juce::String& s)
{
    primary.setButtonText (p);
    secondary.setButtonText (s);
    refresh();
}

void NoticeCard::setProgress (double p, const juce::String& caption)
{
    if (progress < 0.0 && p >= 0.0) shownProgress = 0.0;
    progress = p;
    progressCaption = caption;
    refresh();
}

std::vector<NoticeCard::Point> NoticeCard::pointsFromNotes (const juce::String& md, int max)
{
    std::vector<Point> out;
    bool inList = false;
    for (auto line : juce::StringArray::fromLines (md))
    {
        line = line.trim();
        if (line.startsWith ("- ") || line.startsWith ("* "))
        {
            inList = true;
            auto body = line.substring (2).trim();
            Point p;
            if (body.startsWith ("**") && body.indexOf (2, "**") > 2)
            {
                const int end = body.indexOf (2, "**");
                p.label = body.substring (2, end).trim();
                p.text = body.substring (end + 2).trimCharactersAtStart (":. ").trim();
            }
            else
                p.text = body;
            p.text = p.text.replace ("**", "");
            if (p.label.isNotEmpty() && p.text.isNotEmpty())
                p.text = juce::String::charToString (juce::CharacterFunctions::toUpperCase (p.text[0])) + p.text.substring (1);
            out.push_back (p);
            if ((int) out.size() >= max) break;
        }
        else if (inList && line.startsWith ("#"))
            break;                                     // first section only
    }
    return out;
}

juce::String NoticeCard::headlineFromNotes (const juce::String& md)
{
    for (auto line : juce::StringArray::fromLines (md))
    {
        line = line.trim();
        if (line.startsWith ("**"))
            return line.replace ("**", "").trim();
    }
    return {};
}

juce::TextLayout NoticeCard::pointLayout (const Point& p, float width) const
{
    juce::AttributedString s;
    s.setWordWrap (juce::AttributedString::byWord);
    s.setLineSpacing (2.0f);
    if (p.label.isNotEmpty())
        s.append (p.label + (p.text.isNotEmpty() ? ". " : ""), text (14.0f, Weight::semibold), colour (Col::textPrimary));
    if (p.text.isNotEmpty())
        s.append (p.text, text (14.0f), colour (Col::textSecondary));
    juce::TextLayout l;
    l.createLayout (s, width);
    return l;
}

int NoticeCard::contentHeight (int width) const
{
    const float inner = (float) (width - 2 * pad);
    int h = bannerH + 26;                                   // banner + gap
    if (eyebrow.isNotEmpty()) h += 18;
    h += 34;                                                // title
    if (subtitle.isNotEmpty())
    {
        juce::GlyphArrangement ga;
        ga.addJustifiedText (text (14.5f), subtitle, 0, 0, inner, juce::Justification::centred);
        h += 8 + (int) std::ceil (ga.getBoundingBox (0, -1, true).getHeight());
    }
    if (toVersion.isNotEmpty()) h += 22 + 56 + 20;
    if (! stats.empty()) h += 22 + (int) stats.size() * 44;
    if (! profiles.isEmpty())
    {
        h += 18 + 36;
        if (explanation.isNotEmpty())
        {
            juce::GlyphArrangement ga;
            ga.addJustifiedText (text (13.5f), explanation, 0, 0, inner, juce::Justification::centred);
            h += 12 + (int) std::ceil (ga.getBoundingBox (0, -1, true).getHeight());
        }
    }
    if (! points.empty())
    {
        h += 24 + 22;
        for (auto& p : points) h += (int) std::ceil (pointLayout (p, inner - 22.0f).getHeight()) + 10;
    }
    h += 24 + buttonH + pad - 4;
    return h;
}

void NoticeCard::resized()
{
    const int w = juce::jmin (cardWidth, getWidth() - 40);
    const int h = juce::jmin (measured > 0.0f ? juce::roundToInt (measured) : contentHeight (w), getHeight() - 40);
    card = getLocalBounds().withSizeKeepingCentre (w, h);

    auto bottom = card.reduced (pad, 0).removeFromBottom (pad - 4 + buttonH).removeFromTop (buttonH);
    const bool showButtons = progress < 0.0;
    const bool two = secondary.getButtonText().isNotEmpty();
    primary.setVisible (showButtons && primary.getButtonText().isNotEmpty());
    secondary.setVisible (showButtons && two);
    if (two)
    {
        const int bw = (bottom.getWidth() - Space::lg) / 2;
        secondary.setBounds (bottom.removeFromLeft (bw));
        bottom.removeFromLeft (Space::lg);
    }
    primary.setBounds (bottom);
}

bool NoticeCard::keyPressed (const juce::KeyPress& k)
{
    if (k == juce::KeyPress::escapeKey && progress < 0.0) { if (onButton) onButton (secondary.isVisible() ? 1 : 0); return true; }
    if (k == juce::KeyPress::returnKey && progress < 0.0) { if (onButton) onButton (0); return true; }
    return false;
}

//==============================================================================
void NoticeCard::paintLogo (juce::Graphics& g, juce::Point<float> c, float size, double t)
{
    static const auto logo = juce::ImageCache::getFromMemory (BinaryData::logomark_png, BinaryData::logomark_pngSize);
    const double beat = t * bpm / 60.0;
    const double ph = beat - std::floor (beat);
    const float kick = (float) std::exp (-ph * 6.0);              // 1 on the beat, falls quickly

    // Rings leaving the logo on every beat (the last three beats).
    for (int k = 0; k < 3; ++k)
    {
        const double age = ph + k;                                  // beats since that ring left
        const float r = size * 0.5f + (float) age * size * 0.32f;
        const float a = juce::jmax (0.0f, 0.42f * (1.0f - (float) age / 3.0f));
        g.setColour (brand.withAlpha (a));
        g.drawEllipse (juce::Rectangle<float> (r * 2, r * 2).withCentre (c), 1.6f);
    }
    // Glow.
    {
        juce::ColourGradient glow (brand.withAlpha (0.30f + 0.25f * kick), c, brand.withAlpha (0.0f), c.translated (size * 0.95f, 0), true);
        g.setGradientFill (glow);
        g.fillEllipse (juce::Rectangle<float> (size * 1.9f, size * 1.9f).withCentre (c));
    }
    // Progress ring while downloading.
    if (progress >= 0.0)
    {
        const float r = size * 0.5f + 9.0f;
        juce::Path track, arc;
        track.addCentredArc (c.x, c.y, r, r, 0.0f, 0.0f, juce::MathConstants<float>::twoPi, true);
        g.setColour (juce::Colours::white.withAlpha (0.10f));
        g.strokePath (track, juce::PathStrokeType (4.0f));
        arc.addCentredArc (c.x, c.y, r, r, 0.0f, 0.0f, juce::MathConstants<float>::twoPi * (float) juce::jlimit (0.0, 1.0, shownProgress), true);
        g.setColour (brand);
        g.strokePath (arc, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    // The mark, breathing with the beat.
    const float s = size * (1.0f + 0.045f * kick);
    if (logo.isValid())
        g.drawImage (logo, juce::Rectangle<float> (s, s).withCentre (c), juce::RectanglePlacement::centred);
}

void NoticeCard::paintBanner (juce::Graphics& g, juce::Rectangle<float> b, double t)
{
    juce::Path clip;
    clip.addRoundedRectangle (b.getX(), b.getY(), b.getWidth(), b.getHeight(), 14.0f, 14.0f, true, true, false, false);
    juce::Graphics::ScopedSaveState save (g);
    g.reduceClipRegion (clip);

    juce::ColourGradient bg (juce::Colour (0xff1d3442), b.getTopLeft(), juce::Colour (0xff121417), b.getBottomRight(), false);
    bg.addColour (0.55, juce::Colour (0xff17222b));
    g.setGradientFill (bg);
    g.fillRect (b);

    // A waveform that scrolls under the logo, brighter on the beat.
    const double beat = t * bpm / 60.0;
    const float kick = (float) std::exp (-(beat - std::floor (beat)) * 5.0);
    const int bars = 64;
    const float bw = b.getWidth() / bars, base = b.getBottom();
    for (int i = 0; i < bars; ++i)
    {
        const double x = i * 0.37 + t * 1.6;
        float v = (float) (0.35 + 0.25 * std::sin (x) + 0.2 * std::sin (x * 2.3 + 1.1) + 0.12 * std::sin (x * 5.1 + t * 3.0));
        const float centreDist = std::abs ((i + 0.5f) / bars - 0.5f) * 2.0f;        // quieter under the logo
        v *= 0.35f + 0.65f * centreDist;
        v *= 0.85f + 0.3f * kick;
        const float h = juce::jlimit (3.0f, b.getHeight() * 0.62f, v * b.getHeight() * 0.62f);
        juce::Rectangle<float> bar (b.getX() + i * bw + bw * 0.22f, base - h, bw * 0.56f, h);
        juce::ColourGradient grad (brand.withAlpha (0.55f), bar.getBottomLeft(), brand.withAlpha (0.08f), bar.getTopLeft(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (bar, bw * 0.28f);
    }
    // Fade the bottom into the card.
    juce::ColourGradient fade (colour (Col::bgPanel).withAlpha (0.0f), 0, base - 40.0f, colour (Col::bgPanel), 0, base, false);
    g.setGradientFill (fade);
    g.fillRect (b.withTop (base - 40.0f));

    paintLogo (g, { b.getCentreX(), b.getY() + b.getHeight() * 0.47f }, 84.0f, t);
}

void NoticeCard::paint (juce::Graphics& g)
{
    const double t = now();
    const float appear = (float) juce::jlimit (0.0, 1.0, t / 0.22);
    g.fillAll (juce::Colours::black.withAlpha (0.62f * appear));

    auto c = card.toFloat().translated (0.0f, (1.0f - appear) * 14.0f);
    g.setColour (juce::Colours::black.withAlpha (0.5f));
    g.fillRoundedRectangle (c.translated (0, 10).expanded (6), 18.0f);
    g.setColour (colour (Col::bgPanel));
    g.fillRoundedRectangle (c, 14.0f);

    paintBanner (g, c.withHeight ((float) bannerH), t);
    g.setColour (juce::Colours::white.withAlpha (0.09f));
    g.drawRoundedRectangle (c.reduced (0.5f), 14.0f, 1.0f);

    auto r = c.reduced ((float) pad, 0.0f).withTrimmedTop ((float) bannerH + 10.0f);
    if (eyebrow.isNotEmpty())
    {
        auto f = text (11.5f, Weight::bold).withExtraKerningFactor (0.14f);
        Text::draw (g, eyebrow, r.removeFromTop (18.0f), f, brand, juce::Justification::centred);
    }
    Text::draw (g, title, r.removeFromTop (34.0f), big (24.0f), colour (Col::textPrimary), juce::Justification::centred);
    if (subtitle.isNotEmpty())
    {
        r.removeFromTop (8.0f);
        juce::GlyphArrangement ga;
        ga.addJustifiedText (text (14.5f), subtitle, r.getX(), r.getY() + 14.0f, r.getWidth(), juce::Justification::centred);
        const float h = std::ceil (ga.getBoundingBox (0, -1, true).getHeight());
        g.setColour (colour (Col::textSecondary));
        ga.draw (g);
        r.removeFromTop (h);
    }

    // Update: your version → the new one.
    if (toVersion.isNotEmpty())
    {
        r.removeFromTop (22.0f);
        auto row = r.removeFromTop (56.0f);
        const float pw = 150.0f;
        auto left = row.withWidth (pw).withX (row.getCentreX() - pw - 46.0f);
        auto right = row.withWidth (pw).withX (row.getCentreX() + 46.0f);
        auto pill = [&] (juce::Rectangle<float> p, const juce::String& caption, const juce::String& v, bool isNew)
        {
            g.setColour (isNew ? brand.withAlpha (0.14f) : juce::Colours::white.withAlpha (0.04f));
            g.fillRoundedRectangle (p, 12.0f);
            g.setColour (isNew ? brand.withAlpha (0.8f) : juce::Colours::white.withAlpha (0.12f));
            g.drawRoundedRectangle (p.reduced (0.5f), 12.0f, isNew ? 1.5f : 1.0f);
            auto q = p.reduced (10.0f, 7.0f);
            Text::draw (g, caption, q.removeFromTop (15.0f), text (11.0f, Weight::semibold).withExtraKerningFactor (0.1f),
                        isNew ? brand : colour (Col::textTertiary), juce::Justification::centred);
            Text::draw (g, v, q, big (20.0f), isNew ? colour (Col::textPrimary) : colour (Col::textSecondary), juce::Justification::centred);
        };
        pill (left, "TU VERSIÓN"_u, fromVersion, false);
        pill (right, "NUEVA"_u, toVersion, true);
        // Dots travelling from one to the other.
        const float x0 = left.getRight() + 10.0f, x1 = right.getX() - 10.0f, y = row.getCentreY();
        for (int k = 0; k < 5; ++k)
        {
            const float ph = (float) std::fmod (t * 0.9 + k / 5.0, 1.0);
            const float x = x0 + (x1 - x0 - 8.0f) * ph;
            g.setColour (brand.withAlpha (0.25f + 0.65f * std::sin (ph * juce::MathConstants<float>::pi)));
            g.fillEllipse (juce::Rectangle<float> (5.0f, 5.0f).withCentre ({ x, y }));
        }
        juce::Path arrow;
        arrow.addTriangle (x1 - 7.0f, y - 6.0f, x1 - 7.0f, y + 6.0f, x1 + 1.0f, y);
        g.setColour (brand);
        g.fillPath (arrow);

        auto sz = sizeText (downloadBytes);
        Text::draw (g, (sz.isNotEmpty() ? sz + "  ·  " : juce::String()) + "Se descarga, se verifica y se instala sola"_u,
                    r.removeFromTop (20.0f).translated (0, 4.0f), text (12.5f), colour (Col::textTertiary), juce::Justification::centred);
    }

    // Computer check: bars that fill in.
    if (! stats.empty())
    {
        r.removeFromTop (22.0f);
        for (size_t i = 0; i < stats.size(); ++i)
        {
            auto row = r.removeFromTop (44.0f);
            auto top = row.removeFromTop (20.0f);
            Text::draw (g, stats[i].label, top.removeFromLeft (top.getWidth() * 0.4f), text (13.5f, Weight::semibold), colour (Col::textPrimary));
            Text::draw (g, stats[i].value, top, text (13.0f), colour (Col::textSecondary), juce::Justification::centredRight);
            auto bar = row.removeFromTop (8.0f).translated (0, 3.0f);
            g.setColour (juce::Colours::white.withAlpha (0.07f));
            g.fillRoundedRectangle (bar, 4.0f);
            const float grow = (float) juce::jlimit (0.0, 1.0, (t - 0.25 - 0.18 * (double) i) / 0.9);
            const float ease = 1.0f - std::pow (1.0f - grow, 3.0f);
            auto fill = bar.withWidth (juce::jmax (8.0f, bar.getWidth() * juce::jlimit (0.04f, 1.0f, stats[i].fill) * ease));
            juce::ColourGradient grad (brand.withAlpha (0.55f), fill.getTopLeft(), brand, fill.getTopRight(), false);
            g.setGradientFill (grad);
            g.fillRoundedRectangle (fill, 4.0f);
        }
    }

    // The three profiles, the chosen one lit.
    if (! profiles.isEmpty())
    {
        r.removeFromTop (18.0f);
        auto row = r.removeFromTop (36.0f);
        const float gap = 8.0f, w = (row.getWidth() - gap * (float) (profiles.size() - 1)) / (float) profiles.size();
        for (int i = 0; i < profiles.size(); ++i)
        {
            auto chip = row.removeFromLeft (w);
            row.removeFromLeft (gap);
            const bool on = i == chosenProfile;
            const float pulse = on ? 0.5f + 0.5f * (float) std::sin (t * 3.0) : 0.0f;
            g.setColour (on ? brand.withAlpha (0.18f + 0.06f * pulse) : juce::Colours::white.withAlpha (0.04f));
            g.fillRoundedRectangle (chip, 18.0f);
            g.setColour (on ? brand : juce::Colours::white.withAlpha (0.10f));
            g.drawRoundedRectangle (chip.reduced (0.5f), 18.0f, on ? 1.6f : 1.0f);
            Text::draw (g, (on ? juce::String::fromUTF8 ("✓  ") : juce::String()) + profiles[i], chip,
                        text (12.5f, Weight::bold).withExtraKerningFactor (0.08f), on ? colour (Col::textPrimary) : colour (Col::textTertiary),
                        juce::Justification::centred);
        }
        if (explanation.isNotEmpty())
        {
            r.removeFromTop (12.0f);
            juce::GlyphArrangement ga;
            ga.addJustifiedText (text (13.5f), explanation, r.getX(), r.getY() + 13.0f, r.getWidth(), juce::Justification::centred);
            g.setColour (colour (Col::textSecondary));
            ga.draw (g);
            r.removeFromTop (std::ceil (ga.getBoundingBox (0, -1, true).getHeight()));
        }
    }

    // What's new.
    if (! points.empty())
    {
        r.removeFromTop (24.0f);
        auto head = r.removeFromTop (22.0f);
        Text::draw (g, pointsHeading, head, text (11.5f, Weight::bold).withExtraKerningFactor (0.14f), colour (Col::textTertiary));
        for (auto& p : points)
        {
            auto l = pointLayout (p, r.getWidth() - 22.0f);
            const float h = std::ceil (l.getHeight());
            auto row = r.removeFromTop (h + 10.0f);
            g.setColour (brand);
            g.fillEllipse (juce::Rectangle<float> (6.0f, 6.0f).withCentre ({ row.getX() + 4.0f, row.getY() + 9.5f }));
            l.draw (g, row.withTrimmedLeft (22.0f).withHeight (h));
        }
    }

    // The real height of all this decides the card's height (the estimate can be off by a few lines).
    {
        const float need = (r.getY() - c.getY()) + 24.0f + (float) buttonH + (float) pad - 4.0f;
        if (std::abs (need - measured) > 1.0f)
        {
            measured = need;
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<NoticeCard> (this)] { if (safe != nullptr) safe->resized(); });
        }
    }

    // Download progress in place of the buttons.
    if (progress >= 0.0)
    {
        auto area = c.reduced ((float) pad, 0.0f).removeFromBottom ((float) (pad - 4 + buttonH)).removeFromTop ((float) buttonH);
        auto label = area.removeFromTop (18.0f);
        Text::draw (g, progressCaption, label, text (13.0f), colour (Col::textSecondary));
        Text::drawTabular (g, juce::String (juce::roundToInt (shownProgress * 100.0)) + " %", label, text (13.0f, Weight::semibold),
                           colour (Col::textPrimary), juce::Justification::centredRight);
        auto bar = area.withSizeKeepingCentre (area.getWidth(), 8.0f).translated (0, 4.0f);
        g.setColour (juce::Colours::white.withAlpha (0.07f));
        g.fillRoundedRectangle (bar, 4.0f);
        auto fill = bar.withWidth (juce::jmax (8.0f, bar.getWidth() * (float) juce::jlimit (0.0, 1.0, shownProgress)));
        juce::ColourGradient grad (brand.withAlpha (0.6f), fill.getTopLeft(), brand, fill.getTopRight(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (fill, 4.0f);
        // A shine running over the filled part.
        const float sx = fill.getX() + (float) std::fmod (t * 0.8, 1.0) * fill.getWidth();
        juce::ColourGradient shine (juce::Colours::white.withAlpha (0.0f), sx - 30.0f, 0, juce::Colours::white.withAlpha (0.0f), sx + 30.0f, 0, false);
        shine.addColour (0.5, juce::Colours::white.withAlpha (0.35f));
        g.setGradientFill (shine);
        g.fillRoundedRectangle (fill, 4.0f);
    }
}

} // namespace om
