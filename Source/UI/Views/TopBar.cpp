#include "TopBar.h"
#include "../ControlLayout.h"
#include <BinaryData.h>
#include "../Contact.h"

namespace om
{

//==============================================================================
int BarChip::idealWidth() const
{
    if (iconOnly || getButtonText().isEmpty()) return 32;
    auto f = font (Type::label, Weight::bold);
    f.setExtraKerningFactor (0.06f);
    return 12 + 16 + 7 + (int) std::ceil (juce::GlyphArrangement::getStringWidth (f, getButtonText())) + 4
         + (chevron ? 16 : 0) + 12;
}

void BarChip::paintButton (juce::Graphics& g, bool over, bool down)
{
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    const bool on = getToggleState();
    const auto c = lit.isTransparent() ? accent() : lit;
    if (on)
    {
        g.setColour (c.withAlpha (down ? 0.28f : 0.18f));
        g.fillRoundedRectangle (r, 8.0f);
        g.setColour (c.withAlpha (0.55f));
        g.drawRoundedRectangle (r, 8.0f, 1.0f);
    }
    else if (over || down)
    {
        g.setColour (colour (Col::bgControl).withAlpha (down ? 1.0f : 0.8f));
        g.fillRoundedRectangle (r, 8.0f);
    }
    const auto fg = on ? c.interpolatedWith (juce::Colours::white, 0.35f) : over ? colour (Col::textPrimary) : colour (Col::textSecondary);
    if (iconOnly || getButtonText().isEmpty())
    {
        Icons::draw (g, icon, r.withSizeKeepingCentre (16, 16), fg, 1.5f);
        return;
    }
    auto in = r.reduced (12.0f, 0.0f);
    Icons::draw (g, icon, in.removeFromLeft (16.0f).withSizeKeepingCentre (15, 15), fg, 1.5f);
    in.removeFromLeft (7.0f);
    if (chevron)
        Icons::draw (g, Icon::chevronDown, in.removeFromRight (10.0f).withSizeKeepingCentre (9, 9), fg.withAlpha (0.7f), 1.5f);
    auto f = font (Type::label, Weight::bold);
    f.setExtraKerningFactor (0.06f);
    Text::draw (g, getButtonText(), in, f, fg);
}

//==============================================================================
void StatusChip::set (const juce::String& t, juce::Colour c, float m)
{
    if (t == text && c == col && std::abs (m - meter) < 0.005f) return;
    text = t; col = c; meter = m;
    repaint();
}

int StatusChip::idealWidth() const
{
    const int tw = (int) std::ceil (juce::jmax (juce::GlyphArrangement::getStringWidth (font (Type::body, Weight::semibold), text),
                                                meter >= 0.0f ? 0.0f : 0.0f));
    return 14 + 10 + 8 + juce::jmax (tw, 60) + (meter >= 0.0f ? 44 : 0) + 14;
}

void StatusChip::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    if (isMouseOver() && onClick)
    {
        g.setColour (colour (Col::bgControl).withAlpha (0.7f));
        g.fillRoundedRectangle (r.reduced (2.0f), 7.0f);
    }
    r.reduce (14.0f, 0.0f);

    // Coloured dot with a soft halo.
    auto dot = r.removeFromLeft (10.0f).withSizeKeepingCentre (8, 8);
    g.setColour (col.withAlpha (0.25f));
    g.fillEllipse (dot.expanded (3.0f));
    g.setColour (col);
    g.fillEllipse (dot);
    r.removeFromLeft (8.0f);

    if (meter >= 0.0f)
    {
        // Little load meter at the right.
        auto m = r.removeFromRight (40.0f).withSizeKeepingCentre (40.0f, 5.0f);
        g.setColour (colour (Col::bgField));
        g.fillRoundedRectangle (m, 2.5f);
        g.setColour (col);
        g.fillRoundedRectangle (m.withWidth (juce::jmax (3.0f, m.getWidth() * juce::jlimit (0.0f, 1.0f, meter))), 2.5f);
        r.removeFromRight (4.0f);
    }

    auto top = r.withHeight (r.getHeight() * 0.5f).withTrimmedTop (r.getHeight() * 0.5f - 12.0f);
    auto cf = font (Type::micro, Weight::bold);
    cf.setExtraKerningFactor (0.12f);
    Text::draw (g, caption, top, cf, colour (Col::textTertiary), juce::Justification::bottomLeft);
    auto bottom = r.withTrimmedTop (r.getHeight() * 0.5f).withHeight (15.0f);
    Text::draw (g, text, bottom, font (Type::body, Weight::semibold), colour (Col::textPrimary), juce::Justification::topLeft);
}

//==============================================================================
void RecButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    const bool on = getToggleState();
    const auto red = colour (Col::record);
    const float a = isEnabled() ? 1.0f : 0.4f;
    if (on)
    {
        const float pulse = 0.5f + 0.5f * std::sin ((float) juce::Time::getMillisecondCounter() * 0.006f);
        g.setColour (red.withAlpha (0.85f));
        g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
        auto in = r.reduced (12.0f, 0.0f);
        g.setColour (juce::Colours::white.withAlpha (0.55f + 0.45f * pulse));
        g.fillEllipse (in.removeFromLeft (10.0f).withSizeKeepingCentre (9, 9));
        in.removeFromLeft (8.0f);
        Text::drawTabular (g, getButtonText(), in, font (Type::label, Weight::bold), juce::Colours::white);
        return;
    }
    g.setColour (colour (over || down ? Col::bgControl : Col::bgRaised).withMultipliedAlpha (a));
    g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
    g.setColour (red.withAlpha (0.45f * a));
    g.drawRoundedRectangle (r, r.getHeight() * 0.5f, 1.0f);
    auto in = r.reduced (12.0f, 0.0f);
    g.setColour (red.withMultipliedAlpha (a));
    g.fillEllipse (in.removeFromLeft (10.0f).withSizeKeepingCentre (10, 10));
    in.removeFromLeft (8.0f);
    auto f = font (Type::label, Weight::bold);
    f.setExtraKerningFactor (0.08f);
    Text::draw (g, "REC", in, f, colour (Col::textPrimary).withMultipliedAlpha (a));
}

//==============================================================================
TopBar::TopBar (AudioEngine& e) : engine (e)
{
    for (auto* c : std::initializer_list<juce::Component*> { &audio, &controllers, &cpu, &rec, &settings, &automixBtn, &videoBtn,
                                                             &viewBtn, &windowsBtn, &fxMode, &helpBtn })
        addAndMakeVisible (c);

    audio.onClick       = [this] { if (onOpenSettings) onOpenSettings (1); };
    controllers.onClick = [this] { if (onOpenSettings) onOpenSettings (5); };
    cpu.onClick         = [this] { if (onOpenSettings) onOpenSettings (6); };

    rec.setTooltip ("Grabar la salida master en WAV (~/Música/OpenMix Recordings)"_u);
    rec.onClick = [this] { if (onToggleRecord) onToggleRecord(); };

    settings.setTooltip ("Configuración"_u);
    settings.onClick = [this] { if (onOpenSettings) onOpenSettings (0); };
    automixBtn.setTooltip ("Mezcla automática: abrir / cerrar el panel"_u);
    automixBtn.onClick = [this] { if (onToggleAutoMix) onToggleAutoMix(); };
    videoBtn.setTooltip ("Video: el video de cada deck en lugar del disco, video master en el mixer y página VIDEO en los pads"_u);
    videoBtn.onClick = [this] { if (onToggleVideo) onToggleVideo(); };
    viewBtn.setTooltip ("Vista: disposición (OpenMix, VirtualDJ Pro, Serato, rekordbox, Traktor) y qué secciones se ven"_u);
    viewBtn.onClick = [this] { if (onOpenView) onOpenView (viewBtn); };
    windowsBtn.setTooltip ("Ventanas: mostrar, ocultar y acoplar paneles; modo editor para mover y agrandar cada control"_u);
    windowsBtn.onClick = [this] { if (onOpenWindows) onOpenWindows (windowsBtn); };
    fxMode.setCompact (true);
    fxMode.onChange = [this] (int m) { if (onFxModeChange) onFxModeChange (m); };
    helpBtn.setTooltip ("Ayuda, contacto y reportes: escribinos y te respondemos"_u);
    helpBtn.onClick = [this] { showHelpMenu(); };
}

void TopBar::refresh()
{
    const auto widthsBefore = audio.idealWidth() + controllers.idealWidth() + cpu.idealWidth();
    using S = AudioEngine::DeviceStatus;
    switch (engine.getStatus())
    {
        case S::running:      audio.set (engine.getStatusDetail(), colour (Col::success)); break;
        case S::initialising: audio.set ("Iniciando…"_u, colour (Col::warning)); break;
        case S::error:        audio.set (engine.getStatusDetail(), colour (Col::error)); break;
        case S::disconnected: audio.set ("Desconectado", colour (Col::disconnected)); break;
        case S::unavailable:  audio.set ("Sin salida", colour (Col::warning)); break;
    }
    audio.setTooltip ("Por dónde sale el sonido. Clic para elegir altavoces, auriculares o tarjeta de audio"_u);

    // Controllers: what the plug-and-play library found for the connected devices.
    const auto now = juce::Time::getMillisecondCounter();
    if (controllerLib != nullptr)
    {
        const auto text = controllerLib->summary();
        if (text != lastControllerText || lastMidiCount < 0)
        {
            lastControllerText = text;
            lastMidiCount = 0;
            using CS = ControllerLibrary::Status;
            const auto& devs = controllerLib->devices();
            const auto status = devs.empty() ? CS::noMapping : devs.front().status;
            const bool driverMissing = ! devs.empty() && devs.front().driverPage.isNotEmpty();
            const auto col = devs.empty() ? colour (Col::textTertiary)
                           : driverMissing ? colour (Col::warning)
                           : (status == CS::mapped || status == CS::mappedByUser) ? colour (Col::play)
                           : status == CS::searching ? colour (Col::sync) : colour (Col::warning);
            controllers.set (devs.empty() ? juce::String ("Ninguno conectado") : text, col);
            controllers.setTooltip (devs.empty() ? juce::String::fromUTF8 ("Enchufá un controlador: OpenMix lo reconoce y lo mapea solo")
                                   : driverMissing ? "Este controlador necesita su driver. Clic para ver dónde descargarlo (página oficial del fabricante)"_u
                                   : status == CS::noMapping ? "No hay mapeo para este controlador todavía: mapealo en Configuración › Controladores"_u
                                   : status == CS::offline ? "No se pudo descargar el mapeo (sin conexión). Se reintenta al volver a conectarlo."_u
                                   : juce::String::fromUTF8 ("Controladores — clic para configurar"));
            resized();
        }
    }
    // MIDI device list is polled at 1 Hz (enumeration is not free).
    else if (now - lastMidiPoll > 1000 || lastMidiCount < 0)
    {
        lastMidiPoll = now;
        const int n = juce::MidiInput::getAvailableDevices().size();
        if (n != lastMidiCount)
        {
            lastMidiCount = n;
            if (n == 0) controllers.set ("Ninguno conectado", colour (Col::textTertiary));
            else        controllers.set (juce::String (n) + (n == 1 ? " dispositivo MIDI" : " dispositivos MIDI"), colour (Col::sync));
            controllers.setTooltip (n == 0 ? "No hay dispositivos MIDI conectados" : "Dispositivos MIDI detectados");
            resized();
        }
    }

    const auto load = engine.getCpuUsage();
    const int pct = (int) std::round (load * 100.0);
    cpu.set (juce::String (pct) + " %", load > 0.8 ? colour (Col::error) : load > 0.6 ? colour (Col::warning) : colour (Col::success),
             (float) load);
    cpu.setTooltip ("Carga del audio (DSP). Cortes de audio: "_u + juce::String (juce::jmax (0, engine.getXRunCount())));

    const bool recording = engine.recorder().isRecording();
    rec.setToggleState (recording, juce::dontSendNotification);
    if (recording)
    {
        const int s = (int) engine.recorder().getSecondsRecorded();
        rec.setButtonText (juce::String::formatted ("%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60));
        rec.repaint();                                      // the dot pulses
    }
    else
    {
        rec.setButtonText ("REC");
    }
    rec.setEnabled (recording || engine.getStatus() == S::running);

    const auto clock = juce::Time::getCurrentTime().formatted ("%H:%M");
    if (clock != clockText) { clockText = clock; repaint (clockArea); }

    if (audio.idealWidth() + controllers.idealWidth() + cpu.idealWidth() != widthsBefore)
        resized();
}

void TopBar::resized()
{
    const ControlLayout::Scope controlLayout (*this, "topbar");
    auto r = getLocalBounds().reduced (Space::lg, 0);
    const int ch = 30;                                       // chip height
    auto take = [&] (juce::Component& c, int w, bool fromRight = true)
    {
        auto a = fromRight ? r.removeFromRight (w) : r.removeFromLeft (w);
        c.setBounds (a.withSizeKeepingCentre (w, ch));
    };

    brandArea = r.removeFromLeft (128);
    r.removeFromLeft (Space::lg);

    // Right side, from the edge inwards.
    take (settings, 32);
    take (helpBtn, 32);
    r.removeFromRight (Space::md);
    take (rec, rec.getToggleState() ? 104 : 78);
    r.removeFromRight (Space::lg);

    // Menus show only their icon when the bar is short of room.
    const int statusIdeal = audio.idealWidth() + controllers.idealWidth() + cpu.idealWidth();
    const int fixedRight = automixBtn.idealWidth() + videoBtn.idealWidth() + (fxMode.isVisible() ? 128 + Space::lg : 0) + 2 * Space::xs + Space::lg;
    const bool roomy = r.getWidth() - fixedRight - viewBtn.idealWidth() - windowsBtn.idealWidth() - juce::jmin (statusIdeal, 420) > 0;
    viewBtn.setIconOnly (! roomy);
    windowsBtn.setIconOnly (! roomy);

    take (automixBtn, automixBtn.idealWidth());
    r.removeFromRight (Space::xs);
    take (videoBtn, videoBtn.idealWidth());
    r.removeFromRight (Space::lg);
    if (fxMode.isVisible())
    {
        fxMode.setBounds (r.removeFromRight (128).withSizeKeepingCentre (128, 26));
        r.removeFromRight (Space::lg);
    }
    take (windowsBtn, windowsBtn.idealWidth());
    r.removeFromRight (Space::xs);
    take (viewBtn, viewBtn.idealWidth());
    r.removeFromRight (Space::lg);

    // Status capsule at the left; the audio part gives up width first.
    const int cpuW = cpu.idealWidth(), ctrlW = juce::jmin (controllers.idealWidth(), 230);
    const int audioW = juce::jlimit (110, juce::jmax (110, r.getWidth() - cpuW - ctrlW), audio.idealWidth());
    statusBox = r.removeFromLeft (audioW + ctrlW + cpuW).withSizeKeepingCentre (audioW + ctrlW + cpuW, 34);
    {
        auto b = statusBox;
        audio.setBounds (b.removeFromLeft (audioW));
        controllers.setBounds (b.removeFromLeft (ctrlW));
        cpu.setBounds (b);
    }
    // The clock in what is left, if it fits.
    clockArea = r.getWidth() >= 90 ? r.withSizeKeepingCentre (90, getHeight()) : juce::Rectangle<int>();
}

void TopBar::showHelpMenu()
{
    juce::PopupMenu m;
    m.addSectionHeader ("Ayuda y contacto");
    m.addItem ("Ayudanos a mejorar: escribinos acá", [this] { if (onOpenFeedback) onOpenFeedback(); });
    m.addSeparator();
    m.addItem ("Unite a la comunidad de OpenMix (WhatsApp)", [] { Contact::open (Contact::community()); });
    m.addItem ("Escribinos por Instagram: " + juce::String (Contact::handle()), [] { Contact::open (Contact::instagramChat()); });
    m.addItem ("WhatsApp: buscanos como " + juce::String (Contact::handle()), false, false, nullptr);
    m.addSeparator();
    m.addItem ("Página de OpenMix", [] { Contact::open (Contact::site()); });
    m.addSeparator();
    m.addItem (juce::String::fromUTF8 ("♥  Apoyá OpenMix con una donación"), [] { Contact::open (Contact::donate()); });
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&helpBtn));
}

void TopBar::setAutoMixState (bool panelOpen, bool running)
{
    automixBtn.setToggleState (panelOpen || running, juce::dontSendNotification);
    automixBtn.setLitColour (running ? colour (Col::play) : accent());
}

void TopBar::setVideoState (bool panelOpen, bool outputOn)
{
    videoBtn.setToggleState (panelOpen || outputOn, juce::dontSendNotification);
    videoBtn.setLitColour (outputOn ? colour (Col::play) : accent());
}

void TopBar::paint (juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    g.setGradientFill (juce::ColourGradient (colour (Col::bgPanel), 0.0f, 0.0f, colour (Col::bgApp), 0.0f, bounds.getHeight(), false));
    g.fillRect (bounds);
    g.setColour (colour (Col::line));
    g.fillRect (getLocalBounds().removeFromBottom (1));

    // Brand mark (OpenMix logo).
    static const auto logo = juce::ImageCache::getFromMemory (BinaryData::logomark_png, BinaryData::logomark_pngSize);
    auto b = brandArea.toFloat();
    auto markArea = b.removeFromLeft (28.0f);
    if (logo.isValid())
    {
        const float h = 26.0f, w = h * (float) logo.getWidth() / (float) logo.getHeight();
        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
        g.drawImage (logo, juce::Rectangle<float> (w, h).withCentre (markArea.getCentre()));
    }
    b.removeFromLeft (9.0f);
    auto f = font (Type::deckTitle, Weight::bold);
    f.setExtraKerningFactor (0.14f);
    Text::draw (g, "OPENMIX", b, f, colour (Col::textPrimary), juce::Justification::centredLeft, false);

    // Status capsule with hairlines between its parts.
    auto s = statusBox.toFloat();
    g.setColour (colour (Col::bgRaised).withAlpha (0.8f));
    g.fillRoundedRectangle (s, 9.0f);
    g.setColour (colour (Col::line));
    g.drawRoundedRectangle (s.reduced (0.5f), 9.0f, 1.0f);
    for (auto* c : { &controllers, &cpu })
        g.fillRect ((float) c->getX(), s.getY() + 8.0f, 1.0f, s.getHeight() - 16.0f);

    // Thin separators between the groups of the right side.
    g.setColour (colour (Col::line));
    for (auto x : { viewBtn.getX() - Space::lg / 2 - 1, (fxMode.isVisible() ? fxMode.getX() : videoBtn.getX()) - Space::lg / 2,
                    rec.getX() - Space::lg / 2 })
        g.fillRect ((float) x, bounds.getCentreY() - 9.0f, 1.0f, 18.0f);
    if (fxMode.isVisible())
        g.fillRect ((float) videoBtn.getX() - Space::lg / 2, bounds.getCentreY() - 9.0f, 1.0f, 18.0f);

    if (! clockArea.isEmpty())
        Text::drawTabular (g, clockText, clockArea.toFloat(), font (Type::timer, Weight::semibold), colour (Col::textSecondary),
                           juce::Justification::centred);
}

} // namespace om
