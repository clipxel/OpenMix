#include "DeckView.h"
#include "../ControlLayout.h"
#include "../../Library/Library.h"
#include <thread>

namespace om
{

static juce::String formatTime (double seconds, bool tenths = true)
{
    seconds = juce::jmax (0.0, seconds);
    const int m = (int) (seconds / 60.0);
    const double s = seconds - m * 60.0;
    return tenths ? juce::String::formatted ("%d:%04.1f", m, std::floor (s * 10.0) / 10.0)
                  : juce::String::formatted ("%d:%02d", m, (int) s);
}

static juce::String loopSizeLabel (double beats)
{
    if (beats < 0.99) return "1/" + juce::String ((int) std::round (1.0 / beats));
    return juce::String ((int) std::round (beats));
}

//==============================================================================
/** Beat-grid editor (call-out): nudge, BPM, ×2/÷2, downbeat, tap, reset — all live. */
class GridEditor : public juce::Component, private juce::Timer
{
public:
    explicit GridEditor (Deck& d) : deck (d)
    {
        auto add = [this] (const juce::String& text, const juce::String& tip, std::function<void()> fn)
        {
            auto b = std::make_unique<Button> (text);
            b->setTextType (Type::label, Weight::semibold);
            b->setTooltip (tip);
            b->onClick = std::move (fn);
            addAndMakeVisible (*b);
            buttons.push_back (std::move (b));
            return buttons.back().get();
        };

        bpmField.setFont (font (Type::title, Weight::semibold));
        bpmField.setJustification (juce::Justification::centred);
        bpmField.setInputRestrictions (7, "0123456789.,");
        bpmField.setTooltip ("Escribí el BPM correcto y apretá Enter"_u);
        bpmField.onReturnKey = [this] { applyTyped(); };
        addAndMakeVisible (bpmField);
        applyBtn = add ("APLICAR", "Usar el BPM escrito", [this] { applyTyped(); });
        add ("TAP", "Un toque: la grilla se acomoda ahí (empieza un compás). 4 o más toques al ritmo: fija el BPM"_u, [this] { deck.tapTempo(); });

        // The usual analysis mistakes, with the result shown on the button.
        for (auto [f, label] : { std::pair<double, const char*> { 0.5, "÷2" }, { 2.0, "×2" }, { 1.5, "×1,5" }, { 2.0 / 3.0, "×⅔" } })
            factorBtns.push_back ({ add ({}, "Corregir el BPM: "_u + juce::String::fromUTF8 (label), [this, f = f] { bpmTimes (f); }), f, juce::String::fromUTF8 (label) });

        add ("-0.1",  "BPM -0.1",  [this] { bpmBy (-0.1); });
        add ("-0.01", "BPM -0.01", [this] { bpmBy (-0.01); });
        add ("+0.01", "BPM +0.01", [this] { bpmBy (0.01); });
        add ("+0.1",  "BPM +0.1",  [this] { bpmBy (0.1); });
        add ("<< 10 ms", "Mover la grilla 10 ms antes", [this] { deck.shiftGrid (-0.010); });
        add ("< 1 ms",   "Mover la grilla 1 ms antes",  [this] { deck.shiftGrid (-0.001); });
        add ("1 ms >",   "Mover la grilla 1 ms después", [this] { deck.shiftGrid (0.001); });
        add ("10 ms >>", "Mover la grilla 10 ms después", [this] { deck.shiftGrid (0.010); });
        autoBtn = add ("AJUSTE AUTOMÁTICO"_u, "Con el BPM de arriba, encuentra la grilla exacta sobre los bombos de todo el tema"_u,
                       [this] { autoFit(); });
        autoBtn->setLitColour (colour (Col::play));
        add ("½ BEAT"_u, "Correr toda la grilla medio beat (si quedó en el contratiempo, sobre el hi-hat)"_u,
             [this] { deck.shiftGridBeats (0.5); });
        add ("1 AQUÍ"_u, "Marcar el beat 1 del compás en la posición actual"_u, [this] { deck.setDownbeatHere(); });
        add ("RESTAURAR", "Volver a la grilla del análisis"_u, [this] { deck.resetGrid(); });

        setSize (440, 226);
        refreshField();
        startTimerHz (10);
    }

    void paint (juce::Graphics& g) override
    {
        const auto grid = deck.getGrid();
        auto r = getLocalBounds().toFloat().reduced (12.0f, 8.0f).removeFromTop (22.0f);
        Text::caption (g, "EDITOR DE BPM Y GRILLA", r.removeFromLeft (190.0f), colour (Col::textTertiary), juce::Justification::centredLeft);
        Text::drawTabular (g, busy ? "Ajustando…"_u
                                   : grid.isVariable() ? "Tempo variable: "_u + juce::String (grid.bpmRange().first, 1) + " a "_u + juce::String (grid.bpmRange().second, 1) + " BPM"
                                   : grid.isValid() ? juce::String (grid.bpm, 2) + " BPM  ·  beat 1 en " + juce::String (grid.firstBeatSeconds * 1000.0, 1) + " ms"
                                                    : juce::String ("Sin grilla"),
                           r, font (Type::body, Weight::semibold), colour (Col::textPrimary), juce::Justification::centredRight);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (12, 8);
        r.removeFromTop (28);
        auto line = [&r] (int h) { auto l = r.removeFromTop (h); r.removeFromTop (Space::sm); return l; };
        auto spread = [] (juce::Rectangle<int> l, std::vector<juce::Component*> cs)
        {
            const int w = (l.getWidth() - ((int) cs.size() - 1) * Space::xs) / (int) cs.size();
            for (auto* c : cs) { c->setBounds (l.removeFromLeft (w)); l.removeFromLeft (Space::xs); }
        };
        size_t i = 0;
        auto next = [this, &i] { return (juce::Component*) buttons[i++].get(); };

        auto top = line (Size::controlLg);
        bpmField.setBounds (top.removeFromLeft (140));
        top.removeFromLeft (Space::sm);
        spread (top, { next(), next() });                              // APLICAR, TAP
        spread (line (Size::controlMd), { next(), next(), next(), next() });   // ÷2 ×2 ×1,5 ×⅔
        spread (line (Size::controlMd), { next(), next(), next(), next() });   // fine BPM
        spread (line (Size::controlMd), { next(), next(), next(), next() });   // grid shift
        auto last = line (Size::controlMd);
        auto* autoB = next();
        autoB->setBounds (last.removeFromLeft (last.getWidth() / 2));
        last.removeFromLeft (Space::xs);
        spread (last, { next(), next(), next() });                     // ½ BEAT, 1 AQUÍ, RESTAURAR
    }

private:
    void timerCallback() override
    {
        const auto g = deck.getGrid();
        if (std::abs (g.bpm - shownBpm) > 1.0e-6) refreshField();
        repaint();
    }

    void refreshField()
    {
        const auto g = deck.getGrid();
        shownBpm = g.bpm;
        if (! bpmField.hasKeyboardFocus (true))
            bpmField.setText (g.isValid() ? juce::String (g.bpm, 2) : juce::String(), false);
        for (auto& fb : factorBtns)
            fb.button->setButtonText (g.isValid() ? fb.label + "  " + juce::String (g.bpm * fb.factor, 2) : fb.label);
    }

    void applyTyped()
    {
        const double v = bpmField.getText().replaceCharacter (',', '.').getDoubleValue();
        if (v >= 40.0 && v <= 300.0)
        {
            if (deck.getGrid().isValid()) deck.setBpmKeepingPlayhead (std::round (v * 100.0) / 100.0);
            else deck.setGrid ({ std::round (v * 100.0) / 100.0, deck.getPosition() });
        }
        bpmField.giveAwayKeyboardFocus();
        refreshField();
    }

    void autoFit()
    {
        auto t = deck.getTrack();
        const auto g = deck.getGrid();
        if (t == nullptr || ! g.isValid() || busy) return;
        busy = true;
        autoBtn->setToggleState (true, juce::dontSendNotification);
        juce::Component::SafePointer<GridEditor> self (this);
        Deck* d = &deck;
        std::thread ([t, g, d, self]
        {
            const auto refined = Analysis::refineGrid (t->audio, t->sampleRate, g);
            juce::MessageManager::callAsync ([t, refined, d, self]
            {
                if (d->getTrack() == t) d->setGrid (refined);     // still the same track
                if (self != nullptr) { self->busy = false; self->autoBtn->setToggleState (false, juce::dontSendNotification); self->refreshField(); }
            });
        }).detach();
    }

    void bpmBy (double d)    { const auto g = deck.getGrid(); if (g.isValid()) deck.setBpmKeepingPlayhead (std::round ((g.bpm + d) * 100.0) / 100.0); }
    void bpmTimes (double f) { const auto g = deck.getGrid(); if (g.isValid()) deck.setBpmKeepingPlayhead (std::round (g.bpm * f * 100.0) / 100.0); }

    struct Factor { Button* button; double factor; juce::String label; };

    Deck& deck;
    juce::TextEditor bpmField;
    std::vector<std::unique_ptr<Button>> buttons;
    std::vector<Factor> factorBtns;
    Button* applyBtn = nullptr;
    Button* autoBtn = nullptr;
    double shownBpm = -1.0;
    bool busy = false;
};

static constexpr double padLoopSizes[8] = { 0.25, 0.5, 1, 2, 4, 8, 16, 32 };

//==============================================================================
JogWheel::JogWheel (Deck& d) : deck (d)
{
    setMouseCursor (juce::MouseCursor::DraggingHandCursor);
}

void JogWheel::refresh()
{
    const auto p = deck.getPosition();
    if (video != nullptr && (video->isOpening (deck.getIndex()) || video->isActive()))
        repaint();                                     // the picture changes by itself (opening, clips, titles)
    else if (std::abs (p - lastPos) > 1.0e-9)
    {
        lastPos = p;
        repaint();
    }
}

float JogWheel::angleAt (juce::Point<float> p) const
{
    const auto c = getLocalBounds().toFloat().getCentre();
    return std::atan2 (p.x - c.x, c.y - p.y);
}

void JogWheel::paintVideo (juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();
    const int d = deck.getIndex();
    const auto deckCol = Theme::get().deckColour (d);
    const bool has = deck.hasTrack();
    const double len = deck.getLength(), pos = deck.getPosition();

    // The picture in 16:9, as large as fits, with a thin progress line under it.
    constexpr float bar = 4.0f, gap = 3.0f;
    auto area = bounds.withTrimmedBottom (bar + gap);
    const float w = juce::jmin (area.getWidth(), area.getHeight() * 16.0f / 9.0f);
    const auto pic = juce::Rectangle<float> (w, w * 9.0f / 16.0f).withCentre (area.getCentre());
    {
        juce::Graphics::ScopedSaveState state (g);
        juce::Path shape;
        shape.addRoundedRectangle (pic, Radius::md);
        g.reduceClipRegion (shape);
        video->paintDeck (g, pic, d);
    }
    const auto l = video->layers();
    const bool onAir = (d == l.left && l.mix < 0.999f) || (d == l.right && l.mix > 0.001f);
    g.setColour (onAir ? deckCol : colour (Col::line));
    g.drawRoundedRectangle (pic.reduced (0.5f), Radius::md, onAir ? 2.0f : 1.0f);

    auto progress = juce::Rectangle<float> (pic.getX(), pic.getBottom() + gap, pic.getWidth(), bar);
    g.setColour (deckCol.withAlpha (has ? 0.18f : 0.08f));
    g.fillRoundedRectangle (progress, bar * 0.5f);
    if (has && len > 0.0)
    {
        const bool ending = deck.isPlaying() && len - pos < 30.0;
        g.setColour (ending ? colour (Col::warning) : deckCol);
        g.fillRoundedRectangle (progress.withWidth (progress.getWidth() * (float) juce::jlimit (0.0, 1.0, pos / len)), bar * 0.5f);
    }

    // State in a corner: remaining time, or what is going on with the picture.
    juce::String text;
    if (! has)                                       text = "DECK " + juce::String (d + 1);
    else if (video->isOpening (d))                  text = "Abriendo video..."_u;
    else                                             text = "-" + formatTime (len - pos, false);
    const auto f = font (Type::label, Weight::semibold);
    const float tw = juce::GlyphArrangement::getStringWidth (f, text) + 12.0f;
    auto tag = juce::Rectangle<float> (tw, 20.0f).withPosition (pic.getRight() - tw - 6.0f, pic.getY() + 6.0f);
    if (! has) tag = tag.withCentre (pic.getCentre());
    g.setColour (juce::Colours::black.withAlpha (0.55f));
    g.fillRoundedRectangle (tag, Radius::sm);
    Text::drawTabular (g, text, tag, f, colour (Col::textPrimary), juce::Justification::centred);
}

void JogWheel::paint (juce::Graphics& g)
{
    if (video != nullptr) { paintVideo (g); return; }
    auto bounds = getLocalBounds().toFloat();
    const float d = juce::jmin (bounds.getWidth(), bounds.getHeight()) - 2.0f;
    auto disc = juce::Rectangle<float> (d, d).withCentre (bounds.getCentre());
    const auto deckCol = Theme::get().deckColour (deck.getIndex());
    const bool has = deck.hasTrack();
    const double len = deck.getLength();
    const double pos = deck.getPosition();

    // Outer body
    g.setColour (colour (Col::bgRaised));
    g.fillEllipse (disc);
    g.setColour (colour (Col::line));
    g.drawEllipse (disc.reduced (0.5f), 1.0f);

    // Progress ring (track position) in deck colour
    const float ringW = juce::jmax (4.0f, d * 0.035f);
    auto ring = disc.reduced (ringW * 0.5f + 3.0f);
    juce::Path track;
    track.addCentredArc (ring.getCentreX(), ring.getCentreY(), ring.getWidth() * 0.5f, ring.getHeight() * 0.5f, 0.0f, 0.0f,
                         juce::MathConstants<float>::twoPi, true);
    g.setColour (deckCol.withAlpha (has ? 0.18f : 0.08f));
    g.strokePath (track, juce::PathStrokeType (ringW));

    if (has && len > 0.0)
    {
        const float frac = (float) juce::jlimit (0.0, 1.0, pos / len);
        juce::Path prog;
        prog.addCentredArc (ring.getCentreX(), ring.getCentreY(), ring.getWidth() * 0.5f, ring.getHeight() * 0.5f, 0.0f, 0.0f,
                            juce::MathConstants<float>::twoPi * frac, true);
        const bool ending = deck.isPlaying() && len - pos < 30.0;
        g.setColour (ending ? colour (Col::warning) : deckCol);
        g.strokePath (prog, juce::PathStrokeType (ringW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // Platter
    auto platter = disc.reduced (ringW + 9.0f);
    g.setColour (colour (Col::bgPanel));
    g.fillEllipse (platter);
    g.setColour (colour (Col::line));
    for (float k = 0.25f; k < 0.95f; k += 0.18f)
        g.drawEllipse (platter.reduced (platter.getWidth() * 0.5f * k), 1.0f);

    // Rotating marker: 33⅓ rpm with the real playhead.
    if (has)
    {
        const float a = (float) std::fmod (pos * (33.333 / 60.0), 1.0) * juce::MathConstants<float>::twoPi;
        const auto c = platter.getCentre();
        const float rOut = platter.getWidth() * 0.5f - 3.0f, rIn = rOut - platter.getWidth() * 0.12f;
        g.setColour (colour (Col::textPrimary).withAlpha (0.9f));
        g.drawLine (c.x + std::sin (a) * rIn, c.y - std::cos (a) * rIn, c.x + std::sin (a) * rOut, c.y - std::cos (a) * rOut, 2.5f);
    }

    // Centre: state + remaining
    auto hub = platter.reduced (platter.getWidth() * 0.27f);
    g.setColour (colour (Col::bgRaised));
    g.fillEllipse (hub);
    g.setColour (deckCol.withAlpha (0.5f));
    g.drawEllipse (hub, 1.0f);

    if (has)
    {
        auto inner = hub.reduced (4.0f);
        const auto big = hub.getWidth() > 70.0f ? Type::title : Type::label;
        Text::drawTabular (g, "-" + formatTime (len - pos, false), inner.removeFromTop (inner.getHeight() * 0.58f),
                           font (big, Weight::semibold), colour (Col::textPrimary), juce::Justification::centredBottom);
        Icons::draw (g, deck.isPlaying() ? Icon::play : Icon::pause, inner.withSizeKeepingCentre (9, 9).translated (0, 2),
                     deck.isPlaying() ? colour (Col::play) : colour (Col::textTertiary));
    }
}

void JogWheel::mouseDown (const juce::MouseEvent& e)
{
    dragging = true;
    wasPlaying = deck.isPlaying();
    lastAngle = angleAt (e.position);
    lastX = e.position.x;
    if (deck.isVinylMode())
        deck.setScratching (true);
}

void JogWheel::mouseDrag (const juce::MouseEvent& e)
{
    const float a = angleAt (e.position);
    float delta = a - lastAngle;
    if (delta > juce::MathConstants<float>::pi)  delta -= juce::MathConstants<float>::twoPi;
    if (delta < -juce::MathConstants<float>::pi) delta += juce::MathConstants<float>::twoPi;
    lastAngle = a;
    if (video != nullptr)
    {
        // The picture: drag sideways, its whole width is one turn.
        delta = (e.position.x - lastX) / (float) juce::jmax (1, getWidth()) * juce::MathConstants<float>::twoPi;
        lastX = e.position.x;
    }

    // One revolution = 1.8 s of audio, like a 33⅓ platter.
    const double seconds = (double) delta / juce::MathConstants<double>::twoPi * 1.8;
    if (deck.isScratching()) deck.scratchMove (seconds);
    else if (wasPlaying)     deck.jogBend (juce::jlimit (-1.0, 1.0, seconds * 12.0));
    else                     deck.jogScrub (seconds);
}

void JogWheel::mouseUp (const juce::MouseEvent&)
{
    dragging = false;
    deck.jogBend (0.0);
    deck.setScratching (false);
}

//==============================================================================
DeckView::DeckView (AudioEngine& e, int i)
    : engine (e), deck (e.deck (i)), index (i), overview (deck), localWaveform (deck), jog (deck)
{
    const auto deckCol = Theme::get().deckColour (i);

    for (auto* c : std::initializer_list<juce::Component*> { &overview, &jog, &sync, &cue, &play, &quantize, &keyLock, &slip,
                                                             &pitch, &pitchRange, &pitchZero, &bendDown, &bendUp, &loopHalf, &loopDouble,
                                                             &loopToggle, &loopIn, &loopOut, &jumpBack, &jumpFwd })
        addAndMakeVisible (c);

    addChildComponent (localWaveform);
    localWaveform.onZoom = [this] (double factor) { zoomLocalWaveform (factor); };

    // Transport ------------------------------------------------------------
    play.setLitColour (colour (Col::play));
    play.setTooltip ("Reproducir / pausa");
    play.onClick = [this] { deck.togglePlay(); };

    cue.setLitColour (colour (Col::cue));
    cue.setTextType (Type::body, Weight::bold);
    cue.setTooltip ("Cue: en pausa fija el punto (o lo previsualiza mientras se mantiene); en reproducción vuelve al cue"_u);
    cue.onPress   = [this] { deck.cueDown(); };
    cue.onRelease = [this] { deck.cueUp(); };

    sync.setLitColour (colour (Col::sync));
    sync.setTextType (Type::label, Weight::bold);
    sync.setTooltip (juce::String::fromUTF8 ("Sincroniza tempo y fase con el otro deck. Activado: otro toque lo alinea al instante; mantenelo apretado para apagarlo"));
    sync.onPress = [this] { deck.syncPress(); };
    sync.onRelease = [this] { deck.syncRelease(); };
    sync.onRightClick = [this] (const juce::MouseEvent&)
    {
        juce::PopupMenu m;
        const bool isMaster = engine.masterDeck.load() == index;
        m.addItem ("Deck maestro", true, isMaster, [this, isMaster] { engine.masterDeck = isMaster ? -1 : index; });
        m.addItem ("Maestro automático", true, engine.masterDeck.load() < 0, [this] { engine.masterDeck = -1; });
        m.addSeparator();
        m.addItem (juce::String::fromUTF8 ("Instant doubles: copiar el deck ") + juce::String (engine.otherDeck (index) + 1), ! deck.isPlaying() && engine.deck (engine.otherDeck (index)).hasTrack(),
                   false, [this] { deck.cloneFrom (engine.deck (engine.otherDeck (index))); });
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&sync));
    };

    quantize.setTooltip ("Quantize: cues, loops y saltos caen en tiempo (clic derecho: resolución)"_u);
    quantize.onRightClick = [this] (const juce::MouseEvent&)
    {
        juce::PopupMenu m;
        m.addSectionHeader (juce::String::fromUTF8 ("Resolución del quantize"));
        for (auto [label, beats] : { std::pair<const char*, double> { "1 beat", 1.0 }, { "1/2 beat", 0.5 }, { "1/4 beat", 0.25 }, { "1/8 beat", 0.125 } })
            m.addItem (label, true, std::abs (deck.getQuantizeBeats() - beats) < 1e-9, [this, beats] { deck.setQuantizeBeats (beats); });
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&quantize));
    };
    quantize.onClick = [this] { deck.setQuantize (! deck.isQuantizeOn()); };

    keyLock.setTooltip ("Key lock: cambia el tempo sin cambiar el tono");
    keyLock.onClick = [this] { deck.setKeyLock (! deck.isKeyLock()); };
    slip.setTextType (Type::micro, Weight::bold);
    slip.setTooltip ("Slip: tras un scratch, loop o reverse el tema sigue como si no lo hubieras tocado");
    slip.onClick = [this] { deck.setSlip (! deck.isSlip()); };

    for (auto* b : { &reverseBtn, &brakeBtn, &censorBtn })
    {
        b->setTextType (Type::micro, Weight::bold);
        addAndMakeVisible (*b);
    }
    gridBtn.setTextType (Type::label, Weight::bold);
    gridBtn.setTooltip ("Editor de beatgrid: corregir BPM, fase y beat 1");
    gridBtn.onClick = [this] { openGridEditor(); };
    addAndMakeVisible (gridBtn);

    reverseBtn.setIcon (Icon::reverse);
    brakeBtn.setIcon (Icon::stop);
    censorBtn.setIcon (Icon::censor);
    vinylBtn.setIcon (Icon::jog);
    gridBtn.setIcon (Icon::waveform);
    for (auto* button : { &reverseBtn, &brakeBtn, &censorBtn, &vinylBtn, &gridBtn, &loopToggle })
        button->setCaptionBesideIcon (true);
    for (auto* button : { &loopToggle, &loopHalf, &loopDouble, &loopIn, &loopOut })
        button->setFitCaption (true);
    slip.setFitCaption (true);
    vinylBtn.setTextType (Type::micro, Weight::bold);
    vinylBtn.setTooltip ("VINYL encendido: tocar el jog hace scratch. Apagado (modo CD): el jog solo empuja o busca");
    vinylBtn.onClick = [this] { deck.setVinylMode (! deck.isVinylMode()); };
    addAndMakeVisible (vinylBtn);
    stemsBtn.setTextType (Type::micro, Weight::bold);
    stemsBtn.setFitCaption (true);
    stemsBtn.setTooltip ("STEMS encendido: los temas de este deck se separan en voz, batería, bajo y melodía al cargarlos. "
                         "Apagalo para un enganchado o un tema que no necesita stems (no gasta procesador)"_u);
    stemsBtn.onClick = [this]
    {
        const bool on = ! engine.deckStems[(size_t) index].load();
        engine.setDeckStems (index, on);
        if (on && ! engine.stemAuto.load() && deck.hasTrack()) ensureStems();
        if (onStemSettings) onStemSettings();
    };
    addAndMakeVisible (stemsBtn);
    reverseBtn.setTooltip ("Reverse");
    reverseBtn.onClick = [this] { deck.setReverse (! deck.isReverse()); };
    brakeBtn.setTooltip ("Brake: frena como un tocadiscos al apagarlo");
    brakeBtn.onClick = [this] { deck.brakeStop(); };
    censorBtn.setTooltip ("Censor: reverse mientras se mantiene; al soltar sigue donde estaría"_u);
    censorBtn.onPress = [this] { deck.setCensor (true); };
    censorBtn.onRelease = [this] { deck.setCensor (false); };

    // Pitch -----------------------------------------------------------------
    pitch.setRange (-1.0, 1.0);
    pitch.setDefault (0.0);
    pitch.setTicks (9);
    pitch.setCapColour (deckCol);
    // Club player convention: fader up = slower (−), down = faster (+).
    pitch.bind ({ [this] { return -deck.getPitch() / deck.getPitchRange(); },
                  [this] (double v) { deck.pitchFader (-v * deck.getPitchRange()); } });
    pitch.setTooltip ("Pitch: hacia abajo más rápido, hacia arriba más lento (doble clic: 0 %)");

    pitchRange.setTextType (Type::caption, Weight::semibold);
    pitchRange.setTooltip ("Rango de pitch (clic para cambiar)");
    pitchRange.onClick = [this] { cyclePitchRange(); };

    // Decks 3 and 4 (as on a 4-deck controller): each side has two decks, picked with these buttons.
    // The other deck starts empty and keeps playing while it is not on screen.
    for (int k = 0; k < 2; ++k)
    {
        auto& b = deckPick[(size_t) k];
        const int d = index % 2 + 2 * k;
        b.setButtonText (juce::String (d + 1));
        b.setTextType (Type::micro, Weight::bold);
        b.setClickingTogglesState (false);
        b.setToggleState (d == index, juce::dontSendNotification);
        b.setLitColour (Theme::get().deckColour (d));
        b.setTooltip (d == index ? "Deck " + juce::String (d + 1) + " (en pantalla)"
                                 : "Cambiar al deck " + juce::String (d + 1) + juce::String::fromUTF8 (" en este lado (el deck ")
                                       + juce::String (index + 1) + juce::String::fromUTF8 (" sigue sonando si está en play)"));
        b.onClick = [this, d] { if (d != index) engine.showDeck (d); };
        addAndMakeVisible (b);
    }

    pitchZero.setTooltip ("Pitch a 0 %: un toque vuelve de a poco, dos toques vuelve de una"_u);
    pitchZero.onClick = [this] { deck.pitchResetPressed(); };

    bendDown.setTooltip ("Pitch bend −"_u);
    bendUp.setTooltip ("Pitch bend +");
    bendDown.onPress = [this] { deck.jogBend (-0.35); };
    bendUp.onPress   = [this] { deck.jogBend (0.35); };
    bendDown.onRelease = bendUp.onRelease = [this] { deck.jogBend (0.0); };

    // Loops ------------------------------------------------------------------
    loopToggle.setTextType (Type::label, Weight::bold);
    loopToggle.setTooltip ("Auto loop / salir del loop");
    loopToggle.onClick = [this]
    {
        if (deck.isLoopActive()) deck.exitLoop();
        else                     deck.setAutoLoop (deck.getAutoLoopSize());
    };
    loopHalf.onClick = [this]
    {
        if (deck.isLoopActive()) deck.scaleLoop (0.5);
        else deck.setAutoLoopSize (juce::jmax (1.0 / 32.0, deck.getAutoLoopSize() * 0.5));
    };
    loopDouble.onClick = [this]
    {
        if (deck.isLoopActive()) deck.scaleLoop (2.0);
        else deck.setAutoLoopSize (juce::jmin (32.0, deck.getAutoLoopSize() * 2.0));
    };
    loopIn.onClick  = [this] { deck.loopIn(); };
    loopOut.onClick = [this] { deck.loopOut(); };
    loopIn.setTooltip ("Loop in");
    loopOut.setTooltip ("Loop out");
    jumpBack.onClick = [this] { deck.beatJump (-deck.getAutoLoopSize()); };
    jumpFwd.onClick  = [this] { deck.beatJump (deck.getAutoLoopSize()); };
    jumpBack.setTooltip ("Beat jump atrás (tamaño del loop)"_u);
    jumpFwd.setTooltip ("Beat jump adelante (tamaño del loop)"_u);

    // Pads -------------------------------------------------------------------
    padPageBtn.setTooltip ("Página de los pads: clic para elegir (Hot Cue, Roll, Slicer, Sampler, Stems…)"_u);
    padPageBtn.onClick = [this] { showPadPageMenu(); };
    padPageBtn.setMouseCursor (juce::MouseCursor::PointingHandCursor);
    addAndMakeVisible (padPageBtn);
    padPrev.setTooltip ("Página anterior"_u);
    padNext.setTooltip ("Página siguiente"_u);
    padPrev.onClick = [this] { stepPadPage (-1); };
    padNext.onClick = [this] { stepPadPage (1); };
    addAndMakeVisible (padPrev);
    addAndMakeVisible (padNext);

    for (int p = 0; p < 8; ++p)
    {
        auto b = std::make_unique<Button> (juce::String(), Icon::none, Button::Style::pad);
        b->setTextType (Type::label, Weight::bold);
        // Pads act on press (like hardware); release matters for rolls.
        b->onPress   = [this, p] { padDown (p, juce::ModifierKeys::currentModifiers.isShiftDown()); };
        b->onRelease = [this, p] { padUp (p); };
        b->onRightClick = [this, p] (const juce::MouseEvent&) { padRightClick (p); };
        addAndMakeVisible (*b);
        pads[(size_t) p] = std::move (b);
    }

    setPadMode (PadMode::hotCue);
}

void DeckView::setShowJog (bool s)
{
    showJog = s;
    jog.setVisible (s);
    resized();
    repaint();
}

void DeckView::setVideoMode (bool on)
{
    if (on == videoMode) return;
    videoMode = on;
    jog.setVideo (on ? videoMixer : nullptr);
    resized();
    repaint();
}

void DeckView::nextPadPage()
{
    const auto current = std::find (padPageOrder.begin(), padPageOrder.end(), padMode);
    setPadMode (current == padPageOrder.end() || std::next (current) == padPageOrder.end()
                    ? padPageOrder.front() : *std::next (current));
}

juce::String DeckView::padPageName (PadMode m) const
{
    switch (m)
    {
        case PadMode::hotCue:          return "HOT CUES";
        case PadMode::roll:            return "ROLL";
        case PadMode::loop:            return "LOOP";
        case PadMode::savedLoop:       return "SAVED LOOP";
        case PadMode::jump:            return "BEAT JUMP";
        case PadMode::cueLoop:         return "CUE LOOP";
        case PadMode::slicer:          return "SLICER";
        case PadMode::slicerLoop:      return "SLICER LOOP";
        case PadMode::sampler:         return "SAMPLER";
        case PadMode::velocitySampler: return "VELOCITY SAMPLER";
        case PadMode::stems:           return "STEMS";
        case PadMode::video:           return "VIDEO";
    }
    return {};
}

void DeckView::stepPadPage (int direction)
{
    std::vector<PadMode> pages;
    for (auto m : padMenuOrder)
        if (m != PadMode::video || videoMixer != nullptr) pages.push_back (m);
    auto it = std::find (pages.begin(), pages.end(), padMode);
    const int i = it == pages.end() ? 0 : (int) (it - pages.begin());
    const int n = (int) pages.size();
    setPadMode (pages[(size_t) (((i + direction) % n + n) % n)]);
}

void DeckView::showPadPageMenu()
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("PADS");
    const auto safe = juce::Component::SafePointer<DeckView> (this);
    for (auto m : padMenuOrder)
    {
        if (m == PadMode::stems || m == PadMode::loop) menu.addSeparator();
        juce::String name = padPageName (m);
        if (m == PadMode::stems) name << "  (voz, batería, bajo, melodía)"_u;
        if (m == PadMode::video) name << "  (clips, capa " << juce::String (videoLayer() + 1) << ")";
        menu.addItem (name, m != PadMode::video || videoMixer != nullptr, padMode == m,
                      [safe, m] { if (safe != nullptr) safe->setPadMode (m); });
    }
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&padPageBtn).withMinimumWidth (padPageBtn.getWidth()));
}

void DeckView::PadPageButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (colour (over || down ? Col::bgControlHover : Col::bgControl));
    g.fillRoundedRectangle (r, Radius::md);
    g.setColour (colour (Col::line));
    g.drawRoundedRectangle (r, Radius::md, 1.0f);
    auto in = r.reduced (8.0f, 0.0f);
    Icons::draw (g, Icon::chevronDown, in.removeFromRight (10.0f).withSizeKeepingCentre (9, 9), colour (Col::textSecondary), 1.5f);
    in.removeFromRight (6.0f);
    g.setColour (tint);
    g.fillRoundedRectangle (in.removeFromLeft (3.0f).withSizeKeepingCentre (3.0f, r.getHeight() - 10.0f), 1.5f);
    in.removeFromLeft (7.0f);
    auto f = font (Type::label, Weight::bold);
    f.setExtraKerningFactor (0.05f);
    Text::draw (g, getButtonText(), in, f, colour (Col::textPrimary));
}

void DeckView::setPadMode (PadMode m)
{
    // SLICER LOOP keeps the 8-beat phrase looping while its page is on.
    if (padMode == PadMode::slicerLoop && m != PadMode::slicerLoop) deck.setPhraseLoop (false);
    if (m == PadMode::slicerLoop && padMode != PadMode::slicerLoop) deck.setPhraseLoop (true);
    padMode = m;
    padPageBtn.setButtonText (padPageName (m));
    padPageBtn.repaint();
    updatePads();
    resized();
}

static constexpr double padRollSizes[8] = { 1.0 / 32, 1.0 / 16, 0.125, 0.25, 0.5, 1, 2, 4 };
static constexpr double padJumpSizes[4] = { 1, 4, 8, 16 };

void DeckView::padDown (int p, bool shift, float velocity)
{
    if (shift && (padMode == PadMode::roll || padMode == PadMode::loop || padMode == PadMode::jump
                  || padMode == PadMode::slicer || padMode == PadMode::slicerLoop))
        return;
    switch (padMode)
    {
        case PadMode::hotCue:
            if (shift) deck.clearHotCue (p); else deck.hotCue (p);
            break;
        case PadMode::roll:
            deck.loopRoll (padRollSizes[p], true);
            break;
        case PadMode::loop:
        {
            const double size = padLoopSizes[p];
            if (deck.isLoopActive() && std::abs (deck.getLoopBeats() - size) < 0.01) deck.exitLoop();
            else deck.setAutoLoop (size);
            break;
        }
        case PadMode::savedLoop:
            if (shift) deck.clearSavedLoop (p); else deck.triggerSavedLoop (p);
            break;
        case PadMode::jump:
            deck.beatJump ((p < 4 ? -1.0 : 1.0) * padJumpSizes[p % 4]);
            break;
        case PadMode::cueLoop:
            if (shift) deck.clearHotCue (p); else deck.cueLoop (p);
            break;
        case PadMode::slicer:
        case PadMode::slicerLoop:
            deck.slice (p, true);
            break;
        case PadMode::sampler:
        case PadMode::velocitySampler:
            if (shift) engine.sampler().stop (p);
            else engine.sampler().trigger (p, index, padMode == PadMode::velocitySampler ? velocity : 1.0f);
            break;
        case PadMode::stems:
            stemPad (p, shift);
            break;
        case PadMode::video:
            videoPad (p, shift);
            break;
    }
}

void DeckView::videoPad (int p, bool shift)
{
    if (videoMixer == nullptr) return;
    const int layer = videoLayer();
    if (shift) { videoMixer->stopLayer (layer); return; }             // SHIFT: stop the layer
    if (videoMixer->clip (layer, p).empty()) { chooseClip (p); return; }
    videoMixer->trigger (layer, p);
}

void DeckView::chooseClip (int p)
{
    if (videoMixer == nullptr) return;
    clipChooser = std::make_unique<juce::FileChooser> ("Video o imagen para el pad"_u, juce::File(),
                                                       "*." + VideoMixer::clipExtensions().joinIntoString (";*."));
    clipChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<DeckView> (this), p] (const juce::FileChooser& fc)
        {
            if (safe != nullptr && safe->videoMixer != nullptr && fc.getResult().existsAsFile())
                safe->videoMixer->loadClip (safe->videoLayer(), p, fc.getResult());
        });
}

void DeckView::videoPadMenu (int p)
{
    if (videoMixer == nullptr) return;
    auto* mx = videoMixer;
    const int layer = videoLayer();
    const auto& c = mx->clip (layer, p);
    const auto safe = juce::Component::SafePointer<DeckView> (this);
    juce::PopupMenu menu;
    menu.addSectionHeader ("Video · capa "_u + juce::String (layer + 1) + " · pad " + juce::String (p + 1));
    menu.addItem ("Cargar video o imagen..."_u, [safe, p] { if (safe != nullptr) safe->chooseClip (p); });
    if (! c.empty())
    {
        const int pm = c.playMode, after = c.after, beats = c.beats;
        auto set = [mx, layer, p] (int newMode, int newAfter, int newBeats) { mx->setClipOptions (layer, p, newMode, newAfter, newBeats); };
        menu.addItem ("Detener la capa"_u, mx->playingPad (layer) >= 0, false, [mx, layer] { mx->stopLayer (layer); });
        menu.addSeparator();
        menu.addSectionHeader ("Reproducción"_u);
        menu.addItem ("En bucle"_u, true, pm == VideoMixer::loop, [=] { set (VideoMixer::loop, after, beats); });
        menu.addItem ("Una vez"_u, true, pm == VideoMixer::once, [=] { set (VideoMixer::once, after, beats); });
        juce::PopupMenu autopilot;
        const auto names = VideoMixer::afterNames();
        for (int i = 0; i < names.size(); ++i)
            autopilot.addItem (names[i], true, after == i, [=] { set (pm, i, beats); });
        menu.addSubMenu ("Al terminar (autopiloto)"_u, autopilot);
        juce::PopupMenu length;
        length.addItem ("La del clip"_u, true, beats == 0, [=] { set (pm, after, 0); });
        for (int b : { 1, 2, 4, 8, 16, 32, 64 })
            length.addItem (juce::String (b) + (b == 1 ? " tiempo" : " tiempos") + " (sigue el BPM)", true, beats == b, [=] { set (pm, after, b); });
        menu.addSubMenu ("Duración"_u, length);
        menu.addItem ("Quitar del pad"_u, [mx, layer, p] { mx->clearClip (layer, p); });
    }
    menu.addSeparator();
    menu.addSectionHeader ("Capa "_u + juce::String (layer + 1));
    juce::PopupMenu blendMenu;
    const auto blends = VideoMixer::blendNames();
    for (int i = 0; i < blends.size(); ++i)
        blendMenu.addItem (blends[i], true, mx->layerBlend[(size_t) layer].load() == i,
                           [mx, layer, i] { mx->layerBlend[(size_t) layer] = i; if (mx->onClipsChanged) mx->onClipsChanged(); });
    menu.addSubMenu ("Modo de fusión: "_u + blends[mx->layerBlend[(size_t) layer].load()], blendMenu);
    juce::PopupMenu opacityMenu;
    const int current = juce::roundToInt (mx->layerOpacity[(size_t) layer].load() * 100.0f);
    for (int o : { 100, 75, 50, 25 })
        opacityMenu.addItem (juce::String (o) + " %", true, current == o,
                             [mx, layer, o] { mx->layerOpacity[(size_t) layer] = (float) o / 100.0f; if (mx->onClipsChanged) mx->onClipsChanged(); });
    menu.addSubMenu ("Opacidad: "_u + juce::String (current) + " %", opacityMenu);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (pads[(size_t) p].get()));
}

static const char* const stemNames[4] = { "VOZ", "BATERÍA", "BAJO", "MELODÍA" };

void DeckView::stemPad (int p, bool shift)
{
    if (! deck.hasTrack() || ! ensureStems())
        return;
    if (p < 4)
    {
        if (shift) deck.soloStem (p);           // SHIFT: only this part
        else       deck.toggleStemMute (p);
        return;
    }
    switch (p)
    {
        case 4: deck.soloStem (Deck::stemVocals); break;                     // ACAPELLA
        case 5:                                                              // INSTRUMENTAL
        {
            const bool on = deck.isStemMuted (Deck::stemVocals) && ! deck.isStemMuted (Deck::stemDrums)
                            && ! deck.isStemMuted (Deck::stemBass) && ! deck.isStemMuted (Deck::stemMelody);
            deck.resetStems();
            if (! on) deck.setStemMute (Deck::stemVocals, true);
            break;
        }
        case 6: deck.soloStem (Deck::stemDrums); break;                      // BEAT
        default: deck.resetStems(); break;                                   // TODO
    }
}

bool DeckView::ensureStems()
{
    if (auto s = deck.getStems(); s != nullptr && ! s->hasFailed())
        return true;
    if (! StemSeparator::runtimeAvailable())
    {
        showMessage (StemSeparator::runtimeError(), true);
        return false;
    }
    auto& sep = engine.stemSeparator();
    const auto mode = (StemMode) engine.stemMode.load();
    engine.deckStems[(size_t) index] = true;            // a stems pad asks for them: this deck's STEMS goes on
    if (engine.separateStems (index))
        return true;
    if (sep.isInstalling())
    {
        showMessage ("Bajando el modelo de stems…"_u, false);
        return false;
    }
    const auto mb = juce::String ((double) sep.downloadSize (mode) / 1.0e6, 0);
    const auto name = mode == StemMode::quality ? juce::String ("Calidad") : "Rápido"_u;
    auto safe = juce::Component::SafePointer<DeckView> (this);
    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Stems · "_u + name,
        "Para separar voz, batería, bajo y melodía hace falta bajar el modelo "_u + name + " ("_u + mb
            + " MB) una sola vez. Se guarda en la carpeta de datos de OpenMix."_u,
        "Bajar", "Cancelar", nullptr,
        juce::ModalCallbackFunction::create ([safe, mode] (int r)
        {
            if (r == 0 || safe == nullptr) return;
            safe->engine.stemSeparator().install (mode,
                [safe] (float p) { if (safe != nullptr) safe->showMessage ("Bajando el modelo de stems: "_u + juce::String (juce::roundToInt (p * 100.0f)) + " %", false); },
                [safe] (juce::String error)
                {
                    if (safe == nullptr) return;
                    if (error.isNotEmpty()) { safe->showMessage (error, true); return; }
                    safe->showMessage ("Modelo listo. Separando…"_u, false);
                    for (int d = 0; d < AudioEngine::numDecks; ++d)
                        if ((safe->engine.stemAuto.load() && safe->engine.deckStems[(size_t) d].load()) || d == safe->index)
                            safe->engine.separateStems (d);
                });
        }));
    return false;
}

void DeckView::stemsMenu (juce::Component* target)
{
    juce::PopupMenu m;
    const auto mode = (StemMode) engine.stemMode.load();
    auto safe = juce::Component::SafePointer<DeckView> (this);
    m.addSectionHeader ("Stems");
    m.addItem ("Calidad (HT-Demucs, unos 20 s por tema)", true, mode == StemMode::quality,
               [safe] { if (safe != nullptr) { safe->engine.setStemMode (StemMode::quality); safe->ensureStems(); if (safe->onStemSettings) safe->onStemSettings(); } });
    m.addItem ("Rápido (Spleeter, unos 3 s por tema)"_u, true, mode == StemMode::fast,
               [safe] { if (safe != nullptr) { safe->engine.setStemMode (StemMode::fast); safe->ensureStems(); if (safe->onStemSettings) safe->onStemSettings(); } });
    m.addSeparator();
    m.addItem ("Separar al cargar cada tema", true, engine.stemAuto.load(),
               [safe] { if (safe != nullptr) { safe->engine.setStemAuto (! safe->engine.stemAuto.load()); if (safe->onStemSettings) safe->onStemSettings(); } });
    m.addItem ("Todo encendido", deck.stemsTouched(), false, [safe] { if (safe != nullptr) safe->deck.resetStems(); });
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target));
}

void DeckView::padUp (int p)
{
    if (padMode == PadMode::roll)
        deck.loopRoll (padRollSizes[p], false);
    else if (padMode == PadMode::slicer || padMode == PadMode::slicerLoop)
        deck.slice (p, false);
    else if (padMode == PadMode::hotCue)
        deck.hotCueRelease (p);                 // gate cue: release returns to the cue
}

void DeckView::chooseSample (int slot)
{
    sampleChooser = std::make_unique<juce::FileChooser> ("Cargar sample", engine.sampler().file (slot),
        engine.getFormatManager().getWildcardForAllFormats());
    sampleChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<DeckView> (this), slot] (const juce::FileChooser& chooser)
        {
            if (safe == nullptr || chooser.getResult() == juce::File()) return;
            if (! safe->engine.sampler().load (slot, chooser.getResult(), safe->engine.getFormatManager()))
                safe->showMessage ("No se pudo abrir el sample. Usá un archivo de audio de hasta 60 segundos."_u, true);
            safe->updatePads();
        });
}

void DeckView::padRightClick (int p)
{
    juce::PopupMenu m;
    const auto letter = juce::String (p + 1);
    if (padMode == PadMode::hotCue && deck.getHotCue (p) >= 0.0)
    {
        m.addSectionHeader ("Hot cue " + letter);
        m.addItem ("Borrar", [this, p] { deck.clearHotCue (p); });
    }
    else if (padMode == PadMode::savedLoop && deck.getSavedLoop (p).second > deck.getSavedLoop (p).first)
    {
        m.addSectionHeader ("Loop guardado " + letter);
        m.addItem ("Reemplazar con el loop actual", [this, p] { deck.saveLoop (p); });
        m.addItem ("Borrar", [this, p] { deck.clearSavedLoop (p); });
    }
    else if (padMode == PadMode::stems)
    {
        stemsMenu (pads[(size_t) p].get());
        return;
    }
    else if (padMode == PadMode::video)
    {
        videoPadMenu (p);
        return;
    }
    else if (padMode == PadMode::sampler || padMode == PadMode::velocitySampler)
    {
        auto safe = juce::Component::SafePointer<DeckView> (this);
        m.addItem ("Cargar sample", [safe, p] { if (safe != nullptr) safe->chooseSample (p); });
        m.addItem ("Detener sample", engine.sampler().playing (p), false,
                   [safe, p] { if (safe != nullptr) safe->engine.sampler().stop (p); });
        m.addItem ("Quitar sample", engine.sampler().file (p) != juce::File(), false,
                   [safe, p] { if (safe != nullptr) { safe->engine.sampler().clear (p); safe->updatePads(); } });
    }
    else return;
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (pads[(size_t) p].get()));
}

static juce::String beatsLabel (double beats)
{
    if (beats < 1.0) return "1/" + juce::String ((int) std::round (1.0 / beats));
    return juce::String ((int) std::round (beats));
}

int DeckView::padLed (int pad) const
{
    if (! juce::isPositiveAndBelow (pad, 8)) return 0;
    if (padMode == PadMode::sampler || padMode == PadMode::velocitySampler)
        return engine.sampler().playing (pad) ? 3 : engine.sampler().hasSample (pad) ? 2 : 0;
    if (padMode == PadMode::video)
        return videoMixer == nullptr || videoMixer->clip (videoLayer(), pad).empty() ? 0
             : videoMixer->playingPad (videoLayer()) == pad ? 3 : 2;

    const auto track = deck.getTrack();
    if (track == nullptr) return 0;
    if (padMode == PadMode::stems)
    {
        if (deck.getStems() == nullptr) return 1;
        if (pad < 4) return deck.isStemMuted (pad) ? 1 : 2;
        const bool v = deck.isStemMuted (Deck::stemVocals), dr = deck.isStemMuted (Deck::stemDrums),
                   b = deck.isStemMuted (Deck::stemBass), mel = deck.isStemMuted (Deck::stemMelody);
        const bool lit = pad == 4 ? (! v && dr && b && mel) : pad == 5 ? (v && ! dr && ! b && ! mel)
                       : pad == 6 ? (v && ! dr && b && mel) : false;
        return lit ? 3 : 1;
    }
    if (padMode == PadMode::hotCue) return deck.getHotCue (pad) >= 0.0 ? 2 : 0;
    if (padMode == PadMode::savedLoop)
    {
        const auto [start, end] = deck.getSavedLoop (pad);
        if (end <= start) return 0;
        const bool active = deck.isLoopActive() && std::abs (deck.getLoopStart() - start) < 1e-6
                             && std::abs (deck.getLoopEnd() - end) < 1e-6;
        return active ? 3 : 2;
    }
    if (! track->grid().isValid()) return 0;
    switch (padMode)
    {
        case PadMode::cueLoop:
        {
            const auto cue = deck.getHotCue (pad);
            if (cue < 0.0) return 0;
            return deck.isLoopActive() && std::abs (deck.getLoopStart() - cue) < 0.01 ? 3 : 2;
        }
        case PadMode::roll:
            return deck.isRolling() && std::abs (deck.getRollBeats() - padRollSizes[pad]) < 1e-9 ? 2 : 1;
        case PadMode::loop:
            return deck.isLoopActive() && ! deck.isRolling()
                   && std::abs (deck.getLoopBeats() - padLoopSizes[pad]) < 0.01 ? 3 : 1;
        case PadMode::slicer:
        case PadMode::slicerLoop:
            if (deck.isRolling() && std::abs (deck.getRollBeats() - (-1.0 - pad)) < 1e-9) return 3;
            return deck.slicePlaying() == pad ? 2 : 1;
        case PadMode::jump:
            return 2;
        default:
            return 0;
    }
}

juce::Colour DeckView::padColour (int pad, int level) const
{
    if (level == 0) return juce::Colours::transparentBlack;
    if (level == 3 || (padMode == PadMode::roll && level == 2)) return accent();
    switch (padMode)
    {
        case PadMode::hotCue:
        case PadMode::cueLoop:
        case PadMode::sampler:
        case PadMode::velocitySampler:
        case PadMode::video:
            return Theme::hotCueColour (pad);
        case PadMode::savedLoop:
            return Theme::hotCueColour (pad).withMultipliedSaturation (0.6f);
        case PadMode::stems:
            return pad < 4 ? Theme::hotCueColour (pad * 2) : Theme::get().deckColour (index);
        default:
            return Theme::get().deckColour (index);
    }
}

void DeckView::updatePads()
{
    const bool hasTrack = deck.hasTrack();
    const bool hasGrid = hasTrack && deck.getTrack()->grid().isValid();

    for (int p = 0; p < 8; ++p)
    {
        auto& b = *pads[(size_t) p];
        const int level = padLed (p);
        const auto colour = padColour (p, level);
        b.setPadColour (level == 0 ? std::nullopt
                                  : std::optional { level == 1 ? colour.withAlpha (0.4f) : colour });
        b.setImage (padMode == PadMode::video && videoMixer != nullptr ? videoMixer->clip (videoLayer(), p).thumb : juce::Image());
        switch (padMode)
        {
            case PadMode::video:
            {
                const auto& clip = videoMixer != nullptr ? videoMixer->clip (videoLayer(), p) : VideoMixer::Clip {};
                juce::String tags;
                if (clip.playMode == VideoMixer::once) tags << "1x ";
                if (clip.after == VideoMixer::next) tags << ">> ";
                else if (clip.after == VideoMixer::previous) tags << "<< ";
                else if (clip.after == VideoMixer::random) tags << "? ";
                if (clip.beats > 0) tags << clip.beats << "b";
                const bool loading = videoMixer != nullptr && videoMixer->playingPad (videoLayer()) == p && videoMixer->layerLoading (videoLayer());
                b.setButtonText (clip.empty() ? juce::String (p + 1) : clip.file.getFileNameWithoutExtension());
                b.setSubText (clip.empty() ? juce::String ("VIDEO") : loading ? juce::String ("...") : tags.trim());
                b.setEnabled (videoMixer != nullptr);
                b.setTooltip (clip.empty() ? "Clic: cargar un video, GIF o imagen (también podés arrastrarlo al pad)"_u
                                           : clip.file.getFileName() + " · clic: reproducir · Shift: detener la capa · clic derecho: opciones"_u);
                break;
            }
            case PadMode::sampler:
            case PadMode::velocitySampler:
            {
                const auto file = engine.sampler().file (p);
                const bool loaded = file != juce::File();
                b.setButtonText (juce::String (p + 1));
                b.setSubText (loaded ? file.getFileNameWithoutExtension() : juce::String());
                b.setEnabled (true);
                b.setTooltip (loaded ? file.getFileName() + " · Shift: detener · clic derecho: opciones"_u
                                     : "Clic derecho para cargar un sample");
                break;
            }
            case PadMode::hotCue:
            {
                const auto t = deck.getHotCue (p);
                const auto n = juce::String (p + 1);
                b.setButtonText (n);
                b.setSubText (t >= 0.0 ? formatTime (t) : juce::String());
                b.setEnabled (hasTrack);
                b.setTooltip (t >= 0.0 ? "Saltar al hot cue " + n + juce::String::fromUTF8 (" (⇧-clic o clic derecho: borrar)")
                                       : "Fijar hot cue " + n);
                break;
            }
            case PadMode::roll:
            {
                const double size = padRollSizes[p];
                b.setButtonText (beatsLabel (size));
                b.setSubText ("ROLL");
                b.setEnabled (hasGrid);
                b.setTooltip (hasGrid ? "Loop roll de " + beatsLabel (size) + juce::String::fromUTF8 (" beat mientras se mantiene; al soltar sigue como si nada")
                                      : "Requiere BPM analizado");
                break;
            }
            case PadMode::loop:
            {
                const double size = padLoopSizes[p];
                b.setButtonText (beatsLabel (size));
                b.setSubText ("BEATS");
                b.setEnabled (hasGrid);
                b.setTooltip (hasGrid ? "Auto loop de " + beatsLabel (size) + " beats" : "Requiere BPM analizado");
                break;
            }
            case PadMode::savedLoop:
            {
                const auto [ls, le] = deck.getSavedLoop (p);
                const bool set = le > ls;
                b.setButtonText ("L" + juce::String (p + 1));
                b.setSubText (set ? formatTime (ls) : juce::String());
                b.setEnabled (hasTrack);
                b.setTooltip (set ? juce::String::fromUTF8 ("Activar / salir del loop guardado (⇧-clic: borrar)")
                                  : juce::String ("Guardar el loop actual en este pad"));
                break;
            }
            case PadMode::cueLoop:
            {
                const auto t = deck.getHotCue (p);
                b.setButtonText (juce::String (p + 1));
                b.setSubText (t >= 0.0 ? beatsLabel (deck.getAutoLoopSize()) + " BEATS" : juce::String());
                b.setEnabled (hasGrid);
                b.setTooltip (hasGrid ? (t >= 0.0 ? "Ir al hot cue " + juce::String (p + 1) + " y hacer loop desde ahí (otra vez: salir)"
                                                  : "Fijar el hot cue " + juce::String (p + 1) + juce::String::fromUTF8 (" y hacer loop desde ahí"))
                                      : "Requiere BPM analizado");
                break;
            }
            case PadMode::slicer:
            case PadMode::slicerLoop:
            {
                b.setButtonText (juce::String (p + 1));
                b.setSubText (padMode == PadMode::slicerLoop ? "SL.LOOP" : "SLICE");
                b.setEnabled (hasGrid);
                b.setTooltip (hasGrid ? juce::String::fromUTF8 ("Mantener: repetir el beat ") + juce::String (p + 1)
                                            + juce::String::fromUTF8 (" de la frase de 8; al soltar sigue donde iba")
                                      : "Requiere BPM analizado");
                break;
            }
            case PadMode::stems:
            {
                static const char* const actions[4] = { "ACAPELLA", "INSTRUMENTAL", "BEAT", "TODO" };
                const auto stems = deck.getStems();
                b.setButtonText (juce::String::fromUTF8 (p < 4 ? stemNames[p] : actions[p - 4]));
                juce::String sub;
                if (stems != nullptr && stems->hasFailed()) sub = "ERROR";
                else if (stems != nullptr && ! stems->isComplete()) sub = juce::String (juce::roundToInt (stems->progress() * 100.0f)) + " %";
                else if (p < 4 && stems != nullptr) sub = deck.isStemMuted (p) ? "APAGADO" : juce::String();
                else if (p >= 4) sub = engine.stemMode.load() == (int) StemMode::quality ? "CALIDAD" : "RÁPIDO"_u;
                b.setSubText (sub);
                b.setEnabled (hasTrack);
                b.setTooltip (stems != nullptr && stems->hasFailed() ? stems->getError()
                              : p < 4 ? juce::String::fromUTF8 ("Encender / apagar ") + juce::String::fromUTF8 (stemNames[p]).toLowerCase()
                                            + juce::String::fromUTF8 (" · Shift: solo esta parte · clic derecho: modo Calidad o Rápido")
                              : p == 4 ? juce::String::fromUTF8 ("Solo la voz")
                              : p == 5 ? juce::String::fromUTF8 ("Todo menos la voz")
                              : p == 6 ? juce::String::fromUTF8 ("Solo la batería")
                                       : juce::String::fromUTF8 ("Todas las partes encendidas"));
                break;
            }
            case PadMode::jump:
            {
                const double size = padJumpSizes[p % 4];
                b.setButtonText ((p < 4 ? juce::String::fromUTF8 ("−") : juce::String ("+")) + beatsLabel (size));
                b.setSubText ("BEATS");
                b.setEnabled (hasGrid);
                b.setTooltip (hasGrid ? juce::String::fromUTF8 ("Saltar ") + beatsLabel (size) + (p < 4 ? juce::String::fromUTF8 (" beats atrás") : juce::String (" beats adelante"))
                                      : "Requiere BPM analizado");
                break;
            }
        }
    }
}

void DeckView::cyclePitchRange()
{
    const double ranges[] = { 0.06, 0.08, 0.16, 0.5, 1.0 };
    const auto cur = deck.getPitchRange();
    double next = ranges[0];
    for (int i = 0; i < 5; ++i)
        if (cur < ranges[i] - 1e-6) { next = ranges[i]; break; }
    deck.setPitchRange (next);
}

std::unique_ptr<juce::Component> DeckView::makeGridEditor() { return std::make_unique<GridEditor> (deck); }

void DeckView::openGridEditor()
{
    if (! deck.hasTrack()) return;
    juce::CallOutBox::launchAsynchronously (std::make_unique<GridEditor> (deck), gridBtn.getScreenBounds(), nullptr);
}

void DeckView::mouseDown (const juce::MouseEvent& e)
{
    if (! keyArea.contains (e.getPosition()) || ! deck.hasTrack())
        return;

    juce::PopupMenu m;
    m.addSectionHeader ("Tonalidad");
    m.addItem ("Subir un semitono", [this] { deck.setKeyShift (deck.getKeyShift() + 1); });
    m.addItem ("Bajar un semitono", [this] { deck.setKeyShift (deck.getKeyShift() - 1); });
    m.addItem ("Tonalidad original", deck.getKeyShift() != 0, false, [this] { deck.setKeyShift (0); });
    m.addSeparator();
    const auto other = engine.deck (engine.otherDeck (index)).getEffectiveKey();
    m.addItem ("Igualar con el deck " + juce::String (engine.otherDeck (index) + 1) + (other.isNotEmpty() ? " (" + other + ")" : juce::String()),
               other.isNotEmpty() && deck.getTrack()->meta.key.isNotEmpty(), false, [this, other]
    {
        deck.setKeyShift (Analysis::semitonesToMatch (deck.getTrack()->meta.key, other));
    });
    m.addItem ("Key lock", true, deck.isKeyLock(), [this] { deck.setKeyLock (! deck.isKeyLock()); });
    m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (localAreaToGlobal (keyArea)));
}

void DeckView::showMessage (const juce::String& text, bool isError)
{
    message = text;
    messageIsError = isError;
    messageUntil = juce::Time::getMillisecondCounter() + 4000;
    repaint();
}

//==============================================================================
void DeckView::refresh()
{
    overview.refresh();
    if (localWaveform.isVisible()) localWaveform.refresh();
    if (showJog) jog.refresh();
    pitch.syncFromEngine();

    play.setToggleState (deck.isPlaying(), juce::dontSendNotification);
    cue.setToggleState (deck.hasTrack() && ! deck.isPlaying() && std::abs (deck.getPosition() - deck.getCuePoint()) < 0.02,
                        juce::dontSendNotification);
    sync.setToggleState (deck.isSyncOn(), juce::dontSendNotification);
    quantize.setToggleState (deck.isQuantizeOn(), juce::dontSendNotification);
    {
        const double qb = deck.getQuantizeBeats();
        quantize.setButtonText (qb >= 1.0 ? "Q" : "Q" + juce::String ((int) std::round (1.0 / qb)));
    }
    loopToggle.setToggleState (deck.isLoopActive(), juce::dontSendNotification);
    slip.setToggleState (deck.isSlip(), juce::dontSendNotification);
    vinylBtn.setToggleState (deck.isVinylMode(), juce::dontSendNotification);
    {
        // STEMS: lit while on; while separating, how far it got.
        const bool on = engine.deckStems[(size_t) index].load();
        stemsBtn.setToggleState (on, juce::dontSendNotification);
        juce::String text ("STEMS");
        if (const auto s = deck.getStems(); on && s != nullptr && ! s->isComplete() && ! s->hasFailed())
            text << " " << juce::roundToInt (s->progress() * 100.0f) << "%";
        if (text != shownStemsText) { shownStemsText = text; stemsBtn.setButtonText (text); }
    }
    keyLock.setToggleState (deck.isKeyLock(), juce::dontSendNotification);
    keyLock.setEnabled (deck.hasTrack());
    reverseBtn.setToggleState (deck.isReverse(), juce::dontSendNotification);
    brakeBtn.setToggleState (deck.isBraking(), juce::dontSendNotification);
    censorBtn.setToggleState (deck.isCensor(), juce::dontSendNotification);
    for (auto* b : { &slip, &reverseBtn, &brakeBtn, &censorBtn, &gridBtn })
        b->setEnabled (deck.hasTrack());

    const auto track = deck.getTrack();
    const bool hasGrid = track != nullptr && track->grid().isValid();
    sync.setEnabled (hasGrid);
    for (auto* b : { &loopToggle, &loopHalf, &loopDouble, &jumpBack, &jumpFwd })
        b->setEnabled (hasGrid);
    for (auto* b : { &cue, &play, &loopIn, &loopOut, &bendDown, &bendUp })
        b->setEnabled (track != nullptr);
    // 0 % dot: blinks while gliding back, dim when the pitch is already at 0 %.
    pitchZero.setState (deck.isPitchGliding() && (juce::Time::getMillisecondCounter() / 250) % 2 == 0,
                        std::abs (deck.getPitch()) < 1.0e-6, Theme::get().deckColour (index));

    const auto loopSize = deck.isLoopActive() ? deck.getLoopBeats() : deck.getAutoLoopSize();
    loopToggle.setButtonText ("LOOP " + loopSizeLabel (loopSize));
    pitchRange.setButtonText (juce::String::fromUTF8 ("±") + juce::String ((int) std::round (deck.getPitchRange() * 100.0)) + "%");

    updatePads();

    // Header repaint only when visible text changes (times at 0.1 s resolution).
    const auto pos = deck.getPosition();
    const auto key = juce::String (deck.getEffectiveBpm(), 2) + "|" + juce::String (deck.getPitch(), 5) + "|"
                   + juce::String ((int) (pos * 10.0)) + "|" + juce::String ((juce::pointer_sized_int) track.get())
                   + "|" + juce::String ((int) engine.isLoading (index)) + "|" + juce::String ((int) deck.isSyncOn()) + "|" + juce::String (deck.getKeyShift()) + "|" + juce::String (engine.masterDeck.load())
                   + "|" + juce::String ((int) (juce::Time::getMillisecondCounter() < messageUntil));
    if (key != lastHeaderKey)
    {
        lastHeaderKey = key;
        repaint (headerArea);
        repaint (pitchValueArea);
    }
}

//==============================================================================
void DeckView::setViewLayout (ViewLayout layout, bool showWave)
{
    if (viewLayout == layout && localWaveform.isVisible() == showWave) return;
    viewLayout = layout;
    localWaveform.setVisible (showWave);
    resized();
}

void DeckView::zoomLocalWaveform (double factor)
{
    localWaveSeconds = juce::jlimit (2.0, 32.0, localWaveSeconds * factor);
    localWaveform.setSecondsVisible (localWaveSeconds);
}

void DeckView::resized()
{
    const ControlLayout::Scope controlLayout (*this, "deck");
    auto r = getLocalBounds().reduced (Space::md, Space::sm);
    const int gap = Space::sm;

    headerArea = r.removeFromTop (dense ? 40 : 46);
    // 1 | 3 / 2 | 4: next to the DECK label.
    for (int k = 0; k < 2; ++k)
        deckPick[(size_t) k].setBounds (headerArea.getX() + 48 + k * 24, headerArea.getY() - 1, 24, 16);
    r.removeFromTop (Space::xs);
    if (localWaveform.isVisible())
        localWaveform.setBounds (r.removeFromTop (juce::jlimit (40, 240, r.getHeight() / 5 + juce::jmax (0, r.getHeight() - 440) / 2)));
    overview.setBounds (r.removeFromTop (dense ? 22 : 28));
    r.removeFromTop (gap);

    const bool serato = viewLayout == ViewLayout::serato;
    const bool sidePads = viewLayout == ViewLayout::virtualDj && r.getWidth() >= 400 && r.getHeight() >= 205;
    const int padRows = serato ? 1 : 2;
    // Pads grow with the deck (a large deck gets pads you can hit); without the jog, the room the platter
    // would take goes to the pads and the transport, so a small deck has no empty band in the middle.
    int padRowH = juce::jlimit (26, serato ? 72 : 56, (r.getHeight() - 150) / 3);
    int transportH = serato ? juce::jlimit ((int) Size::transport, 64, r.getHeight() / 9) : (int) Size::transport;
    if (! showJog && ! sidePads)
    {
        const int fixed = padPageRowsHeight + 8 + Size::controlMd + Size::controlSm + 4 * gap;
        const int spare = r.getHeight() - fixed - padRowH * padRows - transportH;
        if (spare > 0)
        {
            const int grow = juce::jmin (spare * 2 / 3 / padRows, 72 - padRowH);
            padRowH += juce::jmax (0, grow);
            transportH = juce::jlimit (Size::transport, 84, transportH + spare - juce::jmax (0, grow) * padRows);
        }
    }
    const int padHeight = padPageRowsHeight + 4 + padRowH * padRows + 4;
    juce::Rectangle<int> loopRow;
    if (sidePads || viewLayout == ViewLayout::rekordbox)
    {
        loopRow = r.removeFromBottom (Size::controlMd);
        r.removeFromBottom (gap);
    }
    if (! sidePads)
    {
        padArea = r.removeFromBottom (padHeight);
        r.removeFromBottom (gap);
    }
    if (loopRow.isEmpty())
    {
        loopRow = r.removeFromBottom (Size::controlMd);
        r.removeFromBottom (gap);
    }
    bodyArea = r;
    slip.setButtonText (sidePads ? "SLP" : "SLIP");

    // Pitch column (right)
    const bool pitchOnLeft = (viewLayout == ViewLayout::rekordbox && index % 2 != 0)
                          || (viewLayout == ViewLayout::traktor && index % 2 == 0);
    auto pitchCol = pitchOnLeft ? r.removeFromLeft (48) : r.removeFromRight (48);
    pitchRange.setBounds (pitchCol.removeFromTop (18));
    auto bendRow = pitchCol.removeFromBottom (20);
    bendDown.setBounds (bendRow.removeFromLeft (19));
    bendUp.setBounds (bendRow.removeFromRight (19));
    pitchValueArea = pitchCol.removeFromBottom (16);
    pitch.setBounds (pitchCol.withTrimmedLeft (12).reduced (3, 2));
    // The 0 % dot: left of the fader, at its centre (the 0 % position).
    pitchZero.setBounds (juce::Rectangle<int> (14, 14).withCentre ({ pitchCol.getX() + 7, pitch.getBounds().getCentreY() }));
    if (pitchOnLeft) r.removeFromLeft (gap); else r.removeFromRight (gap);

    if (sidePads)
    {
        // The pad block grows with the deck (up to square-ish pads), beside the platter.
        auto performance = r.removeFromRight (juce::jlimit (200, 520, r.getWidth() * 45 / 100));
        padRowH = juce::jlimit (26, 80, juce::jmin ((performance.getHeight() - padPageRowsHeight - 12) / padRows,
                                                    (performance.getWidth() - 3 * Space::sm) / 4 - 6));
        const int sideHeight = padPageRowsHeight + 4 + padRowH * padRows + 4 * padRows;
        padArea = performance.withSizeKeepingCentre (performance.getWidth(), juce::jmin (performance.getHeight(), sideHeight));
        r.removeFromRight (gap);
    }

    if (serato && showJog)
    {
        const int diameter = juce::jlimit (0, 340, juce::jmin (r.getHeight(), r.getWidth() / 3));
        auto disc = index % 2 == 0 ? r.removeFromLeft (diameter + gap) : r.removeFromRight (diameter + gap);
        jog.setBounds (disc.withSizeKeepingCentre (diameter, diameter));
    }

    if (sidePads && showJog)
    {
        // Room under the platter for the transport and the REV / BRAKE row.
        const int diameter = juce::jmin (r.getWidth(), juce::jmax (0, r.getHeight() - (Size::transport + Size::controlSm + 3 * Space::xs)));
        auto disc = r.removeFromTop (diameter);
        jog.setBounds (disc.withSizeKeepingCentre (diameter, diameter));
        r.removeFromTop (Space::xs);
    }

    if (showJog && ! serato && ! sidePads)
    {
        // Transport column (left), jog in the middle
        auto col = r.removeFromLeft (juce::jlimit (82, 132, r.getWidth() / 5));      // Q · key lock · SLIP keep their names
        r.removeFromLeft (gap);
        // CUE and PLAY grow with the deck, square-ish like a player's buttons.
        // (SYNC and the Q / key lock / SLIP row above keep their full height.)
        const int above = Size::controlMd + Size::controlSm + 2 * Space::xs + gap;
        const int tH = juce::jlimit (24, juce::jmax (Size::transport + 4, col.getWidth() * 3 / 4), (col.getHeight() - above - gap) / 2);
        play.setBounds (col.removeFromBottom (tH));
        col.removeFromBottom (gap);
        cue.setBounds (col.removeFromBottom (tH));
        col.removeFromBottom (gap);
        sync.setBounds (col.removeFromTop (Size::controlMd));
        col.removeFromTop (Space::xs);
        auto row3 = [&col] (Button& a, Button& b, Button& c)
        {
            auto small = col.removeFromTop (Size::controlSm);
            const int sw = (small.getWidth() - 2 * Space::xs) / 3;
            a.setBounds (small.removeFromLeft (sw));
            small.removeFromLeft (Space::xs);
            b.setBounds (small.removeFromLeft (sw));
            small.removeFromLeft (Space::xs);
            c.setBounds (small);
            col.removeFromTop (Space::xs);
        };
        row3 (quantize, keyLock, slip);

        // REV / BRAKE / CENSOR in the jog area's top-left corner (mirroring VINYL on the right),
        // wide enough for their full names.
        vinylBtn.setBounds (r.getRight() - 64, r.getY(), 64, Size::controlSm);
        stemsBtn.setBounds (r.getRight() - 64, r.getY() + Size::controlSm + Space::xs, 64, Size::controlSm);
        stemsBtn.setVisible (true);
        {
            auto perf = juce::Rectangle<int> (r.getX(), r.getY(), 64, 3 * Size::controlSm + 2 * Space::xs);
            for (auto* b : { &reverseBtn, &brakeBtn, &censorBtn })
            {
                b->setBounds (perf.removeFromTop (Size::controlSm));
                perf.removeFromTop (Space::xs);
                b->setVisible (true);
            }
            vinylBtn.setVisible (true);
        }
        if (videoMode)
        {
            // The deck's video instead of the platter: between the corner buttons at full height,
            // or under them at full width, whichever gives the larger picture.
            constexpr int sideCol = 68, bar = 7;
            const int stackH = 3 * Size::controlSm + 3 * Space::xs;
            const int wBetween = juce::jmin (r.getWidth() - 2 * sideCol, (r.getHeight() - bar) * 16 / 9);
            const int wBelow = juce::jmin (r.getWidth(), (r.getHeight() - stackH - bar) * 16 / 9);
            jog.setBounds (wBelow > wBetween ? r.withTrimmedTop (stackH) : r.reduced (sideCol, 0));
        }
        else
        {
            const int d = juce::jmin (r.getWidth() - (r.getWidth() > r.getHeight() + 110 ? 0 : 60), r.getHeight());
            jog.setBounds (juce::Rectangle<int> (d, d).withCentre (r.getCentre()));
        }
    }
    else
    {
        // Compact: transport as a row, maximum room elsewhere for waveforms.
        const int transportHeight = juce::jmin (transportH, juce::jmax (Size::transport, r.getHeight() - Size::controlSm - Space::xs), r.getHeight());
        const bool transportFirst = serato || viewLayout == ViewLayout::traktor || viewLayout == ViewLayout::virtualDj;
        auto row = transportFirst ? r.removeFromTop (transportHeight) : r.removeFromBottom (transportHeight);
        r.removeFromBottom (Space::xs);
        // CUE and PLAY a little narrower than the SYNC block, so Q, key lock and SLIP keep their names.
        const int w = (row.getWidth() - gap * 2) * 3 / 10;
        cue.setBounds (row.removeFromLeft (w));
        row.removeFromLeft (gap);
        play.setBounds (row.removeFromLeft (w));
        row.removeFromLeft (gap);
        auto right = row;
        sync.setBounds (right.removeFromTop (right.getHeight() / 2 - 1));
        right.removeFromTop (2);
        const int sw = (right.getWidth() - 2 * Space::xs) / 3;
        quantize.setBounds (right.removeFromLeft (sw));
        right.removeFromLeft (Space::xs);
        keyLock.setBounds (right.removeFromLeft (sw));
        right.removeFromLeft (Space::xs);
        slip.setBounds (right);

        // Performance transport row above the main transport (only when it fits whole: on very short
        // screens these stay on the keyboard and the controller).
        const bool perfFits = r.getHeight() >= Size::controlSm;
        for (auto* b : { &reverseBtn, &brakeBtn, &censorBtn, &vinylBtn, &stemsBtn }) b->setVisible (perfFits);
        if (! perfFits) return layoutLoopAndPads (loopRow, padRowH);
        auto perf = r.removeFromBottom (Size::controlSm);
        const int pw = (perf.getWidth() - 4 * Space::xs) / 5;
        reverseBtn.setBounds (perf.removeFromLeft (pw));
        perf.removeFromLeft (Space::xs);
        brakeBtn.setBounds (perf.removeFromLeft (pw));
        perf.removeFromLeft (Space::xs);
        censorBtn.setBounds (perf.removeFromLeft (pw));
        perf.removeFromLeft (Space::xs);
        vinylBtn.setBounds (perf.removeFromLeft (pw));
        perf.removeFromLeft (Space::xs);
        stemsBtn.setBounds (perf);
    }

    layoutLoopAndPads (loopRow, padRowH);
}

void DeckView::layoutLoopAndPads (juce::Rectangle<int> loopRow, int padRowH)
{
    const int gap = Space::sm;

    // Keep the loop controls together and reserve space for beat jump and grid at every width.
    {
        auto lr = loopRow;
        const bool compact = lr.getWidth() < 360;
        // Very narrow: beat jump stays on the keyboard and the controller, so the loop buttons keep their names.
        const bool jumps = lr.getWidth() >= 290;
        jumpBack.setVisible (jumps);
        jumpFwd.setVisible (jumps);
        const int spacing = compact ? 2 : Space::xs;
        const int gridW = compact ? 36 : 52;
        const int small = compact ? juce::jlimit (17, 30, (lr.getWidth() - 54 - gridW - 8 * spacing) / (jumps ? 6 : 4)) : 30;
        auto take = [&lr, spacing] (int width)
        {
            auto bounds = lr.removeFromLeft (width);
            lr.removeFromLeft (spacing);
            return bounds;
        };
        loopToggle.setIcon (compact ? Icon::none : Icon::loop);
        loopToggle.setBounds (take (compact ? 54 : 88));
        loopHalf.setBounds (take (small));
        loopDouble.setBounds (take (small));
        loopIn.setBounds (take (small));
        loopOut.setBounds (take (small));
        lr.removeFromLeft (compact ? 0 : gap);
        if (jumps)
        {
            jumpBack.setBounds (take (small));
            jumpFwd.setBounds (take (small));
        }
        gridBtn.setBounds (lr.removeFromLeft (juce::jmin (gridW, lr.getWidth())));
        loopLabelArea = {};
    }

    // Pads
    {
        auto pa = padArea;
        auto tabs = pa.removeFromTop (padPageRowsHeight);
        padNext.setBounds (tabs.removeFromRight (24));
        padPrev.setBounds (tabs.removeFromRight (24));
        tabs.removeFromRight (Space::xs);
        padPageBtn.tint = Theme::get().deckColour (deck.getIndex());
        padPageBtn.setBounds (tabs);
        pa.removeFromTop (4);
        const int columns = viewLayout == ViewLayout::serato ? 8 : 4;
        const int padGap = columns == 8 ? Space::xs : Space::sm;
        const int pw = (pa.getWidth() - (columns - 1) * padGap) / columns;
        for (int row = 0; row < 8 / columns; ++row)
        {
            auto line = pa.removeFromTop (padRowH);
            for (int c = 0; c < columns; ++c)
            {
                pads[(size_t) (row * columns + c)]->setBounds (c == columns - 1 ? line : line.removeFromLeft (pw));
                line.removeFromLeft (padGap);
            }
            pa.removeFromTop (4);
        }
    }
}

void DeckView::paint (juce::Graphics& g)
{
    g.fillAll (colour (Col::bgPanel));

    const auto deckCol = Theme::get().deckColour (index);
    const auto track = deck.getTrack();
    auto h = headerArea.toFloat();

    // Right block: BPM (largest number on the deck), then time, then key.
    const bool compactHeader = h.getWidth() < 415.0f;
    const float infoGap = compactHeader ? 5.0f : 16.0f;
    auto bpmBlock = h.removeFromRight (compactHeader ? 65.0f : 92.0f);
    const auto bpm = deck.getEffectiveBpm();
    const bool hasBpm = bpm > 0.0;
    const bool isMaster = engine.masterDeck.load() == index;
    Text::caption (g, isMaster ? "BPM · MASTER"_u : deck.isSyncOn() ? "BPM · SYNC"_u : juce::String ("BPM"), bpmBlock.removeFromTop (12.0f),
                   isMaster || deck.isSyncOn() ? colour (Col::sync) : colour (Col::textTertiary), juce::Justification::centredRight);
    Text::drawTabular (g, hasBpm ? juce::String (bpm, 2) : "--.--", bpmBlock.removeFromTop (26.0f),
                       font (compactHeader ? Type::title : Type::display, Weight::semibold), hasBpm ? colour (Col::textPrimary) : colour (Col::textDisabled),
                       juce::Justification::centredRight);
    if (track != nullptr)
    {
        const auto pct = deck.getPitch() * 100.0;
        Text::drawTabular (g, (pct >= 0 ? "+" : "") + juce::String (pct, 2) + "%", bpmBlock, font (Type::label, Weight::medium),
                           std::abs (pct) > 0.005 ? deckCol : colour (Col::textTertiary), juce::Justification::centredRight);
    }

    h.removeFromRight (infoGap);
    auto timeBlock = h.removeFromRight (compactHeader ? 58.0f : 78.0f);
    if (track != nullptr)
    {
        const auto pos = deck.getPosition();
        Text::caption (g, "RESTANTE", timeBlock.removeFromTop (12.0f), colour (Col::textTertiary), juce::Justification::centredRight);
        Text::drawTabular (g, "-" + formatTime (deck.getLength() - pos), timeBlock.removeFromTop (20.0f),
                           font (compactHeader ? Type::body : Type::timer, Weight::medium), colour (Col::textPrimary), juce::Justification::centredRight);
        Text::drawTabular (g, formatTime (pos), timeBlock, font (Type::label), colour (Col::textSecondary), juce::Justification::centredRight);
    }

    h.removeFromRight (infoGap);
    auto keyBlock = h.removeFromRight (compactHeader ? 38.0f : 56.0f);
    keyArea = keyBlock.toNearestInt();
    const auto shift = deck.getKeyShift();
    Text::caption (g, shift != 0 ? "KEY " + juce::String (shift > 0 ? "+" : "") + juce::String (shift) : juce::String ("KEY"),
                   keyBlock.removeFromTop (12.0f), shift != 0 ? accent() : colour (Col::textTertiary), juce::Justification::centredRight);
    const auto keyText = deck.getEffectiveKey().isNotEmpty() ? deck.getEffectiveKey() : juce::String ("—"_u);
    Text::draw (g, keyText, keyBlock.removeFromTop (20.0f), font (Type::body, Weight::semibold),
                colour (keyText == "—"_u ? Col::textDisabled : Col::textPrimary), juce::Justification::centredRight);
    if (keyText != "—"_u)
        Text::draw (g, Analysis::camelotToMusical (keyText), keyBlock, font (Type::label), colour (Col::textSecondary),
                    juce::Justification::centredRight);

    // Left block: deck label, title, artist
    h.removeFromRight (compactHeader ? 4.0f : 12.0f);
    auto label = h.removeFromTop (14.0f);
    Text::draw (g, juce::String ("DECK ") + juce::String (index + 1), label, font (Type::caption, Weight::bold), deckCol);

    if (engine.isLoading (index))
    {
        Text::draw (g, engine.isAnalysingOnLoad (index) ? juce::String::fromUTF8 ("Cargando y analizando…") : juce::String::fromUTF8 ("Cargando…"),
                    h.removeFromTop (20.0f), font (Type::deckTitle, Weight::semibold),
                    colour (Col::textSecondary));
    }
    else if (track != nullptr)
    {
        const auto title = track->meta.title.isNotEmpty() ? track->meta.title : track->file.getFileNameWithoutExtension();
        Text::draw (g, title, h.removeFromTop (20.0f), font (Type::deckTitle, Weight::semibold), colour (Col::textPrimary));
        auto artistLine = track->meta.artist.isNotEmpty() ? track->meta.artist : juce::String ("Artista desconocido");
        if (! track->grid().isValid())
            artistLine << juce::String::fromUTF8 ("  ·  sin BPM detectado");
        Text::draw (g, artistLine, h, font (Type::label), colour (Col::textSecondary));
    }
    else
    {
        Text::draw (g, juce::String::fromUTF8 ("Vacío"), h.removeFromTop (20.0f), font (Type::deckTitle, Weight::semibold),
                    colour (Col::textDisabled));
        Text::draw (g, juce::String::fromUTF8 ("Arrastrá una pista o hacé doble clic en la biblioteca"), h, font (Type::label),
                    colour (Col::textTertiary));
    }

    // Pitch value under the fader
    if (! pitchValueArea.isEmpty())
        Text::drawTabular (g, juce::String (deck.getPitch() * 100.0, 1), pitchValueArea.toFloat(), font (Type::micro, Weight::semibold),
                           colour (Col::textSecondary), juce::Justification::centred);

    // Separator between deck and its surroundings
    g.setColour (colour (Col::line));
    g.fillRect (getLocalBounds().removeFromBottom (1));
}

void DeckView::paintOverChildren (juce::Graphics& g)
{
    if (juce::Time::getMillisecondCounter() < messageUntil && message.isNotEmpty())
    {
        auto r = headerArea.toFloat().withTrimmedTop (16.0f).withHeight (24.0f);
        r = r.withWidth (juce::jmin (r.getWidth(), juce::GlyphArrangement::getStringWidth (font (Type::label, Weight::medium), message) + 34.0f));
        g.setColour (colour (Col::bgMenu));
        g.fillRoundedRectangle (r, Radius::md);
        const auto c = messageIsError ? colour (Col::error) : colour (Col::warning);
        g.setColour (c);
        g.drawRoundedRectangle (r.reduced (0.5f), Radius::md, 1.0f);
        auto inner = r.reduced (8.0f, 0.0f);
        Icons::draw (g, messageIsError ? Icon::error : Icon::warning, inner.removeFromLeft (12.0f).withSizeKeepingCentre (12, 12), c);
        inner.removeFromLeft (6.0f);
        Text::draw (g, message, inner, font (Type::label, Weight::medium), colour (Col::textPrimary));
    }

    if (dragOver)
    {
        g.setColour (Theme::get().deckColour (index).withAlpha (0.12f));
        g.fillRect (getLocalBounds());
        g.setColour (Theme::get().deckColour (index));
        g.drawRect (getLocalBounds(), 2);
    }
}

//==============================================================================
bool DeckView::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (auto& f : files)
        if (Library::isAudioFile (juce::File (f))
            || (padMode == PadMode::video && VideoMixer::isClipFile (juce::File (f)))) return true;
    return false;
}

void DeckView::filesDropped (const juce::StringArray& files, int x, int y)
{
    dragOver = false;
    repaint();
    // VIDEO page: dropped onto a pad, the clips go to that pad and the following ones.
    if (padMode == PadMode::video && videoMixer != nullptr)
        for (int p = 0; p < 8; ++p)
            if (pads[(size_t) p]->getBounds().contains (x, y))
            {
                int slot = p;
                for (const auto& f : files)
                    if (slot < VideoMixer::numPads && VideoMixer::isClipFile (juce::File (f)))
                        videoMixer->loadClip (videoLayer(), slot++, juce::File (f));
                return;
            }
    // Several files at once (or with other files mixed in): the first song goes to this deck.
    if (onLoadRequest)
        for (auto& f : files)
            if (Library::isAudioFile (juce::File (f))) { onLoadRequest (juce::File (f)); break; }
}

bool DeckView::isInterestedInDragSource (const SourceDetails& d)
{
    return d.description.toString().startsWith ("track:");
}

void DeckView::itemDropped (const SourceDetails& d)
{
    dragOver = false;
    repaint();
    if (onLoadRequest)
        onLoadRequest (juce::File (d.description.toString().fromFirstOccurrenceOf ("track:", false, false)));
}

} // namespace om
