#include "VideoMonitor.h"
#include "../ControlLayout.h"
#include "../../Common/Strings.h"

namespace om
{

//==============================================================================
/** The output: the composed picture, alone, on a second screen or projector (or in a window). */
class VideoOutputWindow : public juce::DocumentWindow
{
public:
    VideoOutputWindow (VideoMixer& m, std::function<void()> closed)
        : juce::DocumentWindow ("OpenMix · Salida de video"_u, juce::Colours::black, juce::DocumentWindow::allButtons),
          onClosed (std::move (closed))
    {
        setUsingNativeTitleBar (true);
        setResizable (true, false);
        setContentOwned (new Canvas (m, *this), false);
    }

    void closeButtonPressed() override              { if (onClosed) juce::MessageManager::callAsync (onClosed); }

    void place (const juce::Displays::Display* display, bool fullScreen)
    {
        const auto area = display != nullptr ? display->userBounds.toNearestInt() : juce::Rectangle<int> (100, 100, 960, 540);
        if (fullScreen && display != nullptr)
        {
            setBounds (area);
            setVisible (true);
            setFullScreen (true);
        }
        else
        {
            setFullScreen (false);
            setBounds (area.withSizeKeepingCentre (juce::jmin (960, area.getWidth() - 40), juce::jmin (540, area.getHeight() - 40)));
            setVisible (true);
        }
    }

private:
    class Canvas : public juce::Component, private juce::Timer
    {
    public:
        Canvas (VideoMixer& m, VideoOutputWindow& w) : mixer (m), window (w)
        {
            setOpaque (true);
            setWantsKeyboardFocus (true);
            setSize (960, 540);
            startTimerHz (60);
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (juce::Colours::black);
            const auto img = mixer.frame();
            if (! img.isValid()) return;
            g.setImageResamplingQuality (juce::Graphics::mediumResamplingQuality);
            g.drawImage (img, juce::RectanglePlacement (juce::RectanglePlacement::centred).appliedTo (img.getBounds().toFloat(), getLocalBounds().toFloat()));
        }

        void timerCallback() override
        {
            const auto n = mixer.frameCount();
            if (n != shown) { shown = n; repaint(); }
            setMouseCursor (window.isFullScreen() ? juce::MouseCursor::NoCursor : juce::MouseCursor::NormalCursor);
        }

        void mouseDoubleClick (const juce::MouseEvent&) override   { window.setFullScreen (! window.isFullScreen()); }
        bool keyPressed (const juce::KeyPress& k) override
        {
            if (k == juce::KeyPress::escapeKey && window.isFullScreen()) { window.setFullScreen (false); return true; }
            return false;
        }

    private:
        VideoMixer& mixer;
        VideoOutputWindow& window;
        juce::uint32 shown = 0;
    };

    std::function<void()> onClosed;
};

//==============================================================================
VideoMonitor::VideoMonitor (VideoMixer& m, AudioEngine& e) : mixer (m), engine (e)
{
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    setTooltip ("Video master: lo que sale por la salida. Abajo, qué mueve el crossfader: AUDIO solo el sonido, VIDEO solo la imagen, LINK los dos. Clic: salida, transición, títulos y negro"_u);

    target.setCompact (true);
    target.setSelected (mixer.xfTarget.load());
    target.onChange = [this] (int t) { setTarget (t); };
    addAndMakeVisible (target);

    outputBtn.setTextType (Type::micro, Weight::bold);
    outputBtn.setLitColour (colour (Col::play));
    outputBtn.setTooltip ("Salida de video a otra pantalla o proyector, transición, títulos y negro"_u);
    outputBtn.onClick = [this] { showMenu (&outputBtn); };
    addAndMakeVisible (outputBtn);

    startTimerHz (30);
}

VideoMonitor::~VideoMonitor()
{
    output.reset();
}

void VideoMonitor::setVideoMode (bool on)
{
    videoMode = on;
    // Back on the audio view the crossfader is the sound's again. The output never stops (it has its
    // own window); if it was linked, the picture keeps following what is heard.
    const int chosen = mixer.xfTarget.load();
    engine.crossfaderTarget = on || chosen == (int) AudioEngine::XfTarget::link ? chosen : (int) AudioEngine::XfTarget::audio;
    updateActive();
}

void VideoMonitor::setTarget (int t)
{
    t = juce::jlimit (0, 2, t);
    // Leaving LINK keeps the picture where it is: the video crossfader starts at the mix on screen.
    if (videoMode && engine.crossfaderTarget.load() == (int) AudioEngine::XfTarget::link && t != (int) AudioEngine::XfTarget::link)
        engine.videoCrossfader = mixer.layers().mix * 2.0f - 1.0f;
    mixer.xfTarget = t;
    if (videoMode) engine.crossfaderTarget = t;
    target.setSelected (t);
    if (onSettingsChanged) onSettingsChanged();
}

void VideoMonitor::updateActive()
{
    mixer.setActive (videoMode || output != nullptr || forceActive);
}

void VideoMonitor::timerCallback()
{
    if (! isShowing() && output == nullptr) return;
    target.setSelected (mixer.xfTarget.load());
    outputBtn.setToggleState (output != nullptr, juce::dontSendNotification);
    if (const auto n = mixer.frameCount(); n != lastFrame)
    {
        lastFrame = n;
        repaint (pictureArea());
    }
}

juce::Rectangle<int> VideoMonitor::pictureArea() const
{
    auto r = getLocalBounds().withTrimmedBottom (Size::controlSm + 3);
    const int w = juce::jmin (r.getWidth(), r.getHeight() * 16 / 9);
    return juce::Rectangle<int> (w, w * 9 / 16).withCentre (r.getCentre()).withY (r.getY());
}

void VideoMonitor::resized()
{
    const ControlLayout::Scope controlLayout (*this, "video");
    const auto pic = pictureArea();
    auto row = juce::Rectangle<int> (pic.getX(), pic.getBottom() + 3, pic.getWidth(), Size::controlSm);
    outputBtn.setBounds (row.removeFromRight (juce::jmin (64, row.getWidth() / 3)));
    row.removeFromRight (4);
    target.setBounds (row);
}

void VideoMonitor::paint (juce::Graphics& g)
{
    const auto pic = pictureArea().toFloat();
    g.setColour (juce::Colours::black);
    g.fillRoundedRectangle (pic, Radius::sm);

    if (! VideoMixer::available())
    {
        g.setColour (colour (Col::textSecondary));
        g.setFont (font (Type::micro));
        g.drawFittedText ("Falta FFmpeg: reinstalá OpenMix"_u, pic.reduced (4).toNearestInt(), juce::Justification::centred, 3);
        return;
    }

    if (const auto img = mixer.frame(); img.isValid())
    {
        juce::Graphics::ScopedSaveState state (g);
        juce::Path shape;
        shape.addRoundedRectangle (pic, Radius::sm);
        g.reduceClipRegion (shape);
        g.setImageResamplingQuality (juce::Graphics::mediumResamplingQuality);
        g.drawImage (img, juce::RectanglePlacement (juce::RectanglePlacement::centred).appliedTo (img.getBounds().toFloat(), pic));
    }

    // Live on the output: green frame. Blackout: a red tag.
    g.setColour (output != nullptr ? colour (Col::play) : colour (Col::lineStrong));
    g.drawRoundedRectangle (pic.reduced (0.5f), Radius::sm, output != nullptr ? 2.0f : 1.0f);
    juce::String tag = mixer.blackout.load() ? juce::String ("NEGRO") : output != nullptr ? juce::String ("SALIDA") : juce::String();
    if (tag.isNotEmpty())
    {
        const auto f = font (Type::micro, Weight::bold);
        const float tw = juce::GlyphArrangement::getStringWidth (f, tag) + 8.0f;
        const auto r = juce::Rectangle<float> (tw, 13.0f).withPosition (pic.getX() + 3.0f, pic.getY() + 3.0f);
        g.setColour (mixer.blackout.load() ? colour (Col::record) : colour (Col::play).withAlpha (0.85f));
        g.fillRoundedRectangle (r, 2.0f);
        g.setColour (juce::Colours::white);
        g.setFont (f);
        g.drawText (tag, r, juce::Justification::centred);
    }
}

void VideoMonitor::mouseDown (const juce::MouseEvent& e)
{
    if (pictureArea().contains (e.getPosition()))
        showMenu (this);
}

void VideoMonitor::showMenu (juce::Component* anchor)
{
    const auto safe = juce::Component::SafePointer<VideoMonitor> (this);
    auto changed = [safe] { if (safe != nullptr && safe->onSettingsChanged) safe->onSettingsChanged(); };
    juce::PopupMenu menu;

    menu.addSectionHeader ("Salida de video"_u);
    const auto& displays = juce::Desktop::getInstance().getDisplays().displays;
    for (int i = 0; i < displays.size(); ++i)
    {
        const auto& d = displays.getReference (i);
        const auto px = d.logicalBounds.toDouble() * d.scale;
        const auto name = "Pantalla completa en pantalla "_u + juce::String (i + 1) + (d.isMain ? " (principal)" : "")
                        + " · " + juce::String (juce::roundToInt (px.getWidth())) + "x" + juce::String (juce::roundToInt (px.getHeight()));
        menu.addItem (name, [safe, i] { if (safe != nullptr) safe->openOutput (i, true); });
    }
    menu.addItem ("En una ventana"_u, [safe] { if (safe != nullptr) safe->openOutput (-1, false); });
    if (output != nullptr) menu.addItem ("Cerrar la salida"_u, [safe] { if (safe != nullptr) safe->closeOutput(); });
    juce::PopupMenu res;
    const auto size = mixer.canvasSize();
    for (auto option : { std::pair { 854, 480 }, std::pair { 1280, 720 }, std::pair { 1920, 1080 } })
        res.addItem (juce::String (option.first) + "x" + juce::String (option.second) + (option.second == 720 ? " (recomendada)" : ""),
                     true, size.x == option.first && size.y == option.second,
                     [this, option, changed] { mixer.setCanvasSize (option.first, option.second); changed(); });
    menu.addSubMenu ("Resolución"_u, res);

    menu.addSeparator();
    menu.addSectionHeader ("Mezcla"_u);
    menu.addItem ("NEGRO (fundir la salida a negro)"_u, true, mixer.blackout.load(), [this] { mixer.blackout = ! mixer.blackout.load(); repaint(); });
    juce::PopupMenu xf;
    const char* const xfNames[] = { "AUDIO: solo el sonido", "LINK: sonido y video", "VIDEO: solo la imagen" };
    for (int i = 0; i < 3; ++i)
        xf.addItem (juce::String::fromUTF8 (xfNames[i]), true, mixer.xfTarget.load() == i, [safe, i] { if (safe != nullptr) safe->setTarget (i); });
    menu.addSubMenu ("El crossfader mueve"_u, xf);
    juce::PopupMenu transitions;
    const auto names = VideoMixer::transitionNames();
    for (int i = 0; i < names.size(); ++i)
        transitions.addItem (names[i], true, mixer.transition.load() == i, [this, i, changed] { mixer.transition = i; changed(); });
    menu.addSubMenu ("Transición: "_u + names[mixer.transition.load()], transitions);
    menu.addItem ("Temas sin video: mostrar título y artista"_u, true, mixer.titles.load(),
                  [this, changed] { mixer.titles = ! mixer.titles.load(); changed(); });

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (anchor));
}

void VideoMonitor::openOutput (int display, bool fullScreen)
{
    const auto& displays = juce::Desktop::getInstance().getDisplays().displays;
    if (output == nullptr)
        output = std::make_unique<VideoOutputWindow> (mixer, [safe = juce::Component::SafePointer<VideoMonitor> (this)]
                                                              { if (auto* p = safe.getComponent()) p->closeOutput(); });
    const juce::Displays::Display* d = juce::isPositiveAndBelow (display, displays.size()) ? &displays.getReference (display) : nullptr;
    output->place (d, fullScreen);
    if (display >= 0) lastDisplay = display;
    updateActive();
    repaint();
    if (onActivityChanged) onActivityChanged();
    if (onSettingsChanged) onSettingsChanged();
}

void VideoMonitor::closeOutput()
{
    output.reset();
    updateActive();
    repaint();
    if (onActivityChanged) onActivityChanged();
}

} // namespace om
