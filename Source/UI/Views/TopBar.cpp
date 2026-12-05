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

void StatusChip::setVu (float l, float r, bool clip)
{
    vu = true;
    if (std::abs (l - vuL) < 0.002f && std::abs (r - vuR) < 0.002f && clip == vuClip) return;
    vuL = l; vuR = r; vuClip = clip;
    repaint();
}

int StatusChip::idealWidth() const
{
    if (vu) return 14 + 10 + 8 + 76 + 14;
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

    if (vu)
    {
        // Master level: two thin bars (L over R), green → amber → red, clip lights the end.
        auto area = r.withSizeKeepingCentre (r.getWidth(), 11.0f);
        auto bar = [&] (juce::Rectangle<float> b, float v)
        {
            g.setColour (colour (Col::bgField));
            g.fillRoundedRectangle (b, 1.5f);
            const float w = b.getWidth() * juce::jlimit (0.0f, 1.0f, v);
            const float segs[] = { 0.70f, 0.90f, 1.0f };
            const juce::Colour cols[] = { colour (Col::success), colour (Col::warning), colour (Col::error) };
            float x0 = 0.0f;
            for (int i = 0; i < 3; ++i)
            {
                const float x1 = juce::jmin (w, b.getWidth() * segs[i]);
                if (x1 > x0) { g.setColour (cols[i]); g.fillRect (b.getX() + x0, b.getY(), x1 - x0, b.getHeight()); }
                x0 = juce::jmax (x0, b.getWidth() * segs[i]);
            }
        };
        auto clipBox = area.removeFromRight (4.0f);
        area.removeFromRight (2.0f);
        bar (area.removeFromTop (4.0f), vuL);
        area.removeFromTop (3.0f);
        bar (area.removeFromTop (4.0f), vuR);
        g.setColour (vuClip ? colour (Col::error) : colour (Col::bgField));
        g.fillRoundedRectangle (clipBox, 1.5f);
        return;
    }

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

void QuantizeButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    const bool on = getToggleState();
    const auto c = accent();
    if (on)
    {
        g.setColour (c.withAlpha (down ? 0.32f : 0.2f));
        g.fillRoundedRectangle (r, 8.0f);
        g.setColour (c.withAlpha (0.7f));
        g.drawRoundedRectangle (r, 8.0f, 1.0f);
    }
    else
    {
        g.setColour (colour (Col::bgControl).withAlpha (over || down ? 1.0f : 0.55f));
        g.fillRoundedRectangle (r, 8.0f);
        g.setColour (colour (Col::line));
        g.drawRoundedRectangle (r, 8.0f, 1.0f);
    }
    const auto fg = on ? c.interpolatedWith (juce::Colours::white, 0.4f) : over ? colour (Col::textSecondary) : colour (Col::textTertiary);
    Text::draw (g, label, r, font (Type::label, Weight::bold), fg, juce::Justification::centred);
}

//==============================================================================
TopBar::TopBar (AudioEngine& e) : engine (e)
{
    for (auto* c : std::initializer_list<juce::Component*> { &audio, &controllers, &cpu, &quantizeBtn, &rec, &settings, &automixBtn, &videoBtn,
                                                             &viewBtn, &windowsBtn, &fxMode, &helpBtn })
        addAndMakeVisible (c);

    audio.onClick       = [this] { if (onOpenSettings) onOpenSettings (1); };
    controllers.onClick = [this] { if (onOpenSettings) onOpenSettings (5); };
    cpu.onClick         = [this] { if (onOpenSettings) onOpenSettings (6); };

    quantizeBtn.setTooltip ("QUANTIZE (todos los decks). Encendido: hot cues, loops y saltos caen en la grilla, a tiempo. "
                            "Apagado: todo pasa en el momento exacto en que tocás. Clic derecho: resolución."_u);
    quantizeBtn.onClick = [this] { engine.deck (0).setQuantize (! engine.deck (0).isQuantizeOn()); refresh(); };
    quantizeBtn.onRightClick = [this]
    {
        juce::PopupMenu m;
        m.addSectionHeader (juce::String::fromUTF8 ("Resolución del quantize"));
        m.addItem ("Quantize encendido", true, engine.deck (0).isQuantizeOn(), [this] { engine.deck (0).setQuantize (! engine.deck (0).isQuantizeOn()); });
        m.addSeparator();
        for (auto [label, beats] : { std::pair<const char*, double> { "1 beat", 1.0 }, { "1/2 beat", 0.5 }, { "1/4 beat", 0.25 }, { "1/8 beat", 0.125 } })
            m.addItem (label, true, std::abs (engine.deck (0).getQuantizeBeats() - beats) < 1e-9, [this, beats] { engine.deck (0).setQuantizeBeats (beats); });
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&quantizeBtn));
    };

    rec.setTooltip ("Grabar la salida master en WAV (~/Música/OpenMix Recordings)"_u);
    rec.onClick = [this] { if (onToggleRecord) onToggleRecord(); };

    settings.setTooltip ("Configuración"_u);
    settings.onClick = [this] { if (onOpenSettings) onOpenSettings (0); };
    automixBtn.setTooltip ("Mezcla automática: abrir / cerrar el panel"_u);
    automixBtn.onClick = [this] { if (onToggleAutoMix) onToggleAutoMix(); };
    videoBtn.setTooltip ("Video: el video de cada deck en lugar del disco, video master en el mixer y página VIDEO en los pads"_u);
    videoBtn.onClick = [this] { if (onToggleVideo) onToggleVideo(); };
    viewBtn.setTooltip ("Vista: disposición (OpenMix, Alternativa, Serato, rekordbox, Traktor) y qué secciones se ven"_u);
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
    {
        const bool qOn = engine.deck (0).isQuantizeOn();
        const double qb = engine.deck (0).getQuantizeBeats();
        const juce::String ql = qb >= 1.0 ? "Q" : "Q" + juce::String ((int) std::round (1.0 / qb));
        if (quantizeBtn.getToggleState() != qOn || quantizeBtn.label != ql)
        {
            quantizeBtn.setToggleState (qOn, juce::dontSendNotification);
            quantizeBtn.label = ql;
            quantizeBtn.repaint();
        }
    }
    const auto widthsBefore = audio.idealWidth() + controllers.idealWidth() + cpu.idealWidth();
    using S = AudioEngine::DeviceStatus;
    switch (engine.getStatus())
    {
        case S::running:      audio.set ({}, colour (Col::success)); break;
        case S::initialising: audio.set ({}, colour (Col::warning)); break;
        case S::error:        audio.set ({}, colour (Col::error)); break;
        case S::disconnected: audio.set ({}, colour (Col::disconnected)); break;
        case S::unavailable:  audio.set ({}, colour (Col::warning)); break;
    }
    {
        // Master VU: peaks since the last frame, with a meter's fall.
        const auto [pl, pr] = engine.masterMeter().drainSecondary();
        const double nowMs = juce::Time::getMillisecondCounterHiRes();
        if (juce::jmax (pl, pr) >= MeterState::clipThreshold) vuClipUntil = nowMs + 1500.0;
        auto fall = [] (float& lvl, float peak) { lvl = juce::jmax (LevelMeter::dbToNorm (juce::Decibels::gainToDecibels (peak, -100.0f)), lvl - 0.03f); };
        fall (vuL, pl);
        fall (vuR, pr);
        audio.setVu (vuL, vuR, nowMs < vuClipUntil);
    }
    {
        const auto detail = engine.getStatusDetail();
        audio.setTooltip ("Nivel de la salida master"_u + (detail.isNotEmpty() ? " (" + detail + ")" : juce::String())
                          + ". Clic para elegir altavoces, auriculares o tarjeta de audio"_u);
    }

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

    const auto clock = juce::Time::getCurrentTime().formatted ("%H:%M:%S");
    if (clock != clockText) { clockText = clock; repaint (clockArea); }

    if (audio.idealWidth() + controllers.idealWidth() + cpu.idealWidth() != widthsBefore)
        resized();
}

void TopBar::resized()
{
    const ControlLayout::Scope controlLayout (*this, "topbar");
    auto r = getLocalBounds().reduced (Space::lg, 0);
    const int ch = 30;                                       // chip height

    brandArea = r.removeFromLeft (128);
    r.removeFromLeft (Space::lg);

    // The clock always shows, centred over the mixer (or the bar).
    const int clockW = (int) std::ceil (juce::GlyphArrangement::getStringWidth (font (Type::timer, Weight::semibold), "00:00:00")) + 16;
    const int cx = juce::jlimit (r.getX() + clockW / 2, r.getRight() - clockW / 2, clockCentre >= 0 ? clockCentre : getWidth() / 2);
    clockArea = juce::Rectangle<int> (cx - clockW / 2, 0, clockW, getHeight());

    // Right side, from the edge inwards; the menus drop their names if they would reach the clock.
    const int fxW = fxMode.isVisible() ? 128 : 0;
    auto layoutRight = [&] (juce::Rectangle<int> rr, bool names)
    {
        viewBtn.setIconOnly (! names);
        windowsBtn.setIconOnly (! names);
        auto takeR = [&] (juce::Component& c, int w) { c.setBounds (rr.removeFromRight (w).withSizeKeepingCentre (w, ch)); };
        takeR (settings, 32);
        takeR (helpBtn, 32);
        rr.removeFromRight (Space::md);
        takeR (rec, rec.getToggleState() ? 104 : 78);
        rr.removeFromRight (Space::lg);
        automixBtn.setIconOnly (! names && rr.getWidth() < 520);
        videoBtn.setIconOnly (! names && rr.getWidth() < 520);
        takeR (automixBtn, automixBtn.idealWidth());
        rr.removeFromRight (Space::xs);
        takeR (videoBtn, videoBtn.idealWidth());
        rr.removeFromRight (Space::lg);
        if (fxW > 0)
        {
            fxMode.setBounds (rr.removeFromRight (fxW).withSizeKeepingCentre (fxW, 26));
            rr.removeFromRight (Space::lg);
        }
        takeR (windowsBtn, windowsBtn.idealWidth());
        rr.removeFromRight (Space::xs);
        takeR (viewBtn, viewBtn.idealWidth());
        return rr;
    };
    auto rest = layoutRight (r, true);
    if (viewBtn.getX() < clockArea.getRight() + Space::lg)
        rest = layoutRight (r, false);
    juce::ignoreUnused (rest);

    // Status capsule at the left, up to the clock; the controller part gives up width first.
    const int qW = 34;
    const int left = r.getX(), limit = clockArea.getX() - Space::lg - Space::sm - qW;
    const int audioW = audio.idealWidth(), cpuW = cpu.idealWidth();
    const int ctrlW = juce::jlimit (0, 230, juce::jmin (controllers.idealWidth(), limit - left - audioW - cpuW));
    controllers.setVisible (ctrlW >= 90);
    const int ctrlUsed = controllers.isVisible() ? ctrlW : 0;
    statusBox = juce::Rectangle<int> (left, 0, audioW + ctrlUsed + cpuW, getHeight()).withSizeKeepingCentre (audioW + ctrlUsed + cpuW, 34);
    {
        auto b = statusBox;
        audio.setBounds (b.removeFromLeft (audioW));
        if (ctrlUsed > 0) controllers.setBounds (b.removeFromLeft (ctrlUsed));
        cpu.setBounds (b);
    }
    quantizeBtn.setBounds (juce::Rectangle<int> (statusBox.getRight() + Space::sm, 0, qW, getHeight()).withSizeKeepingCentre (qW, ch));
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
        if (c->isVisible()) g.fillRect ((float) c->getX(), s.getY() + 8.0f, 1.0f, s.getHeight() - 16.0f);

    // Thin separators between the groups of the right side.
    g.setColour (colour (Col::line));
    for (auto x : { viewBtn.getX() - Space::lg / 2 - 1, (fxMode.isVisible() ? fxMode.getX() : videoBtn.getX()) - Space::lg / 2,
                    rec.getX() - Space::lg / 2 })
        g.fillRect ((float) x, bounds.getCentreY() - 9.0f, 1.0f, 18.0f);
    if (fxMode.isVisible())
        g.fillRect ((float) videoBtn.getX() - Space::lg / 2, bounds.getCentreY() - 9.0f, 1.0f, 18.0f);

    Text::drawTabular (g, clockText, clockArea.toFloat(), font (Type::timer, Weight::semibold), colour (Col::textSecondary),
                           juce::Justification::centred);
}

} // namespace om
