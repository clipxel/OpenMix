#pragma once

#include "../Components/Controls.h"
#include "../../Common/Strings.h"
#include <BinaryData.h>

namespace om
{

/** Rounded button of the notice: filled in the brand blue (main action) or quiet (the other). */
class NoticeButton : public juce::Button
{
public:
    explicit NoticeButton (bool isPrimary) : juce::Button ({}), filled (isPrimary) {}
    void paintButton (juce::Graphics&, bool over, bool down) override;
private:
    bool filled;
};

/** The big OpenMix notice (new version, first-launch computer check): an animated logo on a banner
    that "plays" like a waveform, a title, a graphic for the kind of notice and up to two buttons.
    Lives on top of the main window like the feedback card. */
class NoticeCard : public juce::Component, private juce::Timer
{
public:
    struct Point { juce::String label, text; };                         // "**label**: text" bullets
    struct Stat  { juce::String label, value; float fill = 0.0f; };    // a bar of the computer check

    NoticeCard();
    ~NoticeCard() override;

    // Content (call before showing; any can change while it is up).
    void setEyebrow (const juce::String& s)              { eyebrow = s; refresh(); }
    void setTitle (const juce::String& s)                { title = s; refresh(); }
    void setSubtitle (const juce::String& s)             { subtitle = s; refresh(); }
    /** Update: the version the DJ has → the new one, with the download size. */
    void setVersions (const juce::String& from, const juce::String& to, juce::int64 bytes);
    /** Bullets with a bold start; `heading` above them ("NOVEDADES"). */
    void setPoints (const juce::String& heading, std::vector<Point>);
    /** Computer check: bars, the three profiles with the chosen one lit, and what it does. */
    void setStats (std::vector<Stat>);
    void setProfiles (const juce::StringArray& names, int chosen, const juce::String& explanation);
    void setButtons (const juce::String& primary, const juce::String& secondary);
    /** 0–1 shows a progress bar (and a ring around the logo) instead of the buttons; < 0 hides it. */
    void setProgress (double p, const juce::String& caption = {});

    /** 0 = primary, 1 = secondary or Esc. */
    std::function<void (int)> onButton;

    /** Release notes (Markdown) → the bullets of their first section (up to `max`). */
    static std::vector<Point> pointsFromNotes (const juce::String& markdown, int max = 5);
    /** The bold first line of the notes, without the asterisks. */
    static juce::String headlineFromNotes (const juce::String& markdown);

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void mouseDown (const juce::MouseEvent&) override {}

    /** Snapshots: freeze the animation at this many seconds. */
    void freezeAt (double seconds)
    {
        frozen = seconds; stopTimer();
        if (progress >= 0.0) shownProgress = progress;
        if (getWidth() > 0 && getHeight() > 0)
        {
            juce::Image im (juce::Image::ARGB, getWidth(), getHeight(), true);   // measures the content
            juce::Graphics g (im);
            paint (g);
        }
        resized(); repaint();
    }

private:
    void timerCallback() override;
    void refresh()                                       { resized(); repaint(); }
    double now() const;
    int contentHeight (int width) const;
    void paintBanner (juce::Graphics&, juce::Rectangle<float>, double t);
    void paintLogo (juce::Graphics&, juce::Point<float> centre, float size, double t);
    juce::TextLayout pointLayout (const Point&, float width) const;

    juce::String eyebrow, title, subtitle, pointsHeading, explanation, progressCaption;
    juce::String fromVersion, toVersion;
    juce::int64 downloadBytes = 0;
    std::vector<Point> points;
    std::vector<Stat> stats;
    juce::StringArray profiles;
    int chosenProfile = -1;
    double progress = -1.0, shownProgress = 0.0;
    double started = 0.0, frozen = -1.0;

    NoticeButton primary { true }, secondary { false };
    float measured = 0.0f;                                // content height found while painting
    juce::Rectangle<int> card;
};

} // namespace om
