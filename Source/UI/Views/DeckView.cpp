#include "DeckView.h"
#include "../ControlLayout.h"
#include "FxPanel.h"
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

static constexpr std::array<double, 11> skinLoopSizes { 1.0 / 32, 1.0 / 16, 1.0 / 8, 1.0 / 4, 1.0 / 2, 1.0, 2.0, 4.0, 8.0, 16.0, 32.0 };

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
    if (face == 1) { paintRekordbox (g); return; }
    if (face == 2) { paintSerato (g); return; }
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

    for (auto* c : std::initializer_list<juce::Component*> { &overview, &jog, &sync, &cue, &play, &keyLock, &slip,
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

    // FX rows (VirtualDJ view): clic on the name switches the effect, the arrow picks it, the slider is its
    // level and the gear shows its settings.
    for (int k = 0; k < (int) fxRows.size(); ++k)
    {
        auto& row = fxRows[(size_t) k];
        auto& fx = engine.deckFx (i, k);
        row.type.setTextType (Type::micro, Weight::bold);
        row.type.setFitCaption (true);
        row.type.setLitColour (deckCol);
        row.type.setTooltip ("Clic: activar o desactivar el efecto"_u);
        row.type.onClick = [&fx] { fx.enabled = ! fx.enabled.load(); };
        row.arrow.setTooltip ("Elegir otro efecto"_u);
        row.arrow.onClick = [this, k] { FxPanel::showTypeMenu (engine, index, k, &fxRows[(size_t) k].type); };
        row.level.setRange (0.0, 1.0);
        row.level.setDefault (0.5);
        row.level.setCapColour (deckCol);
        row.level.setTooltip ("Cantidad del efecto (doble clic: la de siempre)"_u);
        row.level.formatter = [] (double v) { return juce::String ((int) std::round (v * 100)) + "%"; };
        row.level.bind ({ [&fx] { return (double) fx.wet.load(); }, [&fx] (double v) { fx.wet = (float) v; } });
        row.edit.setTooltip ("Ajustes del efecto"_u);
        row.edit.onClick = [this, k] { showFxEditor (k); };
        for (auto* c : std::initializer_list<juce::Component*> { &row.type, &row.arrow, &row.level, &row.edit })
            addChildComponent (c);
    }

    ejectBtn.setTooltip ("Expulsar el tema (con el deck parado)"_u);
    ejectBtn.onClick = [this] { if (! deck.isPlaying()) deck.setTrack (nullptr); };
    stopBtn.setTooltip ("Stop: parar y volver al cue"_u);
    stopBtn.onClick = [this] { deck.setPlaying (false); deck.seek (deck.getCuePoint()); };
    userSlider.setRange (-12.0, 12.0, 1.0);
    userSlider.setDefault (0.0);
    userSlider.setCapColour (deckCol);
    userSlider.setTooltip ("Tono: sube o baja la tonalidad en semitonos (doble clic: original)"_u);
    userSlider.formatter = [] (double v) { const int k = (int) std::round (v); return (k > 0 ? "+" : "") + juce::String (k); };
    userSlider.bind ({ [this] { return (double) deck.getKeyShift(); }, [this] (double v) { deck.setKeyShift ((int) std::round (v)); } });
    pitchBack.setTooltip ("Volver el pitch a 0 de a poco (doble clic en el fader: al instante)"_u);
    pitchBack.onClick = [this] { deck.pitchResetPressed(); };
    for (auto* c : std::initializer_list<juce::Component*> { &ejectBtn, &stopBtn, &userSlider, &pitchBack })
        addChildComponent (c);

    // Traktor, rekordbox and Serato views ----------------------------------------
    masterBtn.setTooltip ("Deck maestro: el tempo que siguen los demás al sincronizar"_u);
    masterBtn.setLitColour (colour (Col::sync));
    masterBtn.onClick = [this] { engine.masterDeck = engine.masterDeck.load() == index ? -1 : index; };
    cupBtn.setTooltip ("CUP: vuelve al cue y arranca al soltar"_u);
    cupBtn.onPress = [this] { if (deck.hasTrack()) { deck.setPlaying (false); deck.seek (deck.getCuePoint()); } };
    cupBtn.onRelease = [this] { if (deck.hasTrack()) deck.setPlaying (true); };
    keySyncBtn.setTooltip ("Key sync: lleva la tonalidad a la del otro deck"_u);
    keySyncBtn.onClick = [this]
    {
        const auto other = engine.deck (engine.otherDeck (index)).getEffectiveKey();
        if (deck.hasTrack() && other.isNotEmpty() && deck.getTrack()->meta.key.isNotEmpty())
            deck.setKeyShift (Analysis::semitonesToMatch (deck.getTrack()->meta.key, other));
    };
    syncOffBtn.setTooltip ("Apagar el sync"_u);
    syncOffBtn.onClick = [this] { deck.setSync (false); };
    toStartBtn.setTooltip ("Ir al comienzo del tema"_u);
    toStartBtn.onClick = [this] { if (deck.hasTrack()) deck.seek (0.0); };
    advBtn.setTooltip ("Mostrar u ocultar los pads"_u);
    advBtn.onClick = [this] { skinPadsOpen = ! skinPadsOpen; advBtn.setIcon (skinPadsOpen ? Icon::chevronUp : Icon::chevronDown); resized(); repaint(); };
    keyDown.setTooltip ("Bajar un semitono"_u);
    keyUp.setTooltip ("Subir un semitono"_u);
    keyDown.onClick = [this] { deck.setKeyShift (deck.getKeyShift() - 1); };
    keyUp.onClick = [this] { deck.setKeyShift (deck.getKeyShift() + 1); };
    auBtn.setTooltip ("Auto beat loop: el número es el tamaño, las flechas lo cambian"_u);
    maBtn.setTooltip ("Loop manual: IN y OUT"_u);
    auBtn.onClick = [this] { rbManual = false; resized(); };
    maBtn.onClick = [this] { rbManual = true; resized(); };
    activeBtn.setTooltip ("Activar o salir del loop"_u);
    activeBtn.onClick = [this]
    {
        if (deck.isLoopActive()) deck.exitLoop();
        else if (deck.getLoopEnd() > deck.getLoopStart()) deck.reloop();
        else deck.setAutoLoop (deck.getAutoLoopSize());
    };
    editGridBtn.setTooltip ("Editor de grilla (BPM y beat 1)"_u);
    editGridBtn.onClick = [this] { openGridEditor(); };
    for (int k = 0; k < (int) loopSizeBtns.size(); ++k)
    {
        auto& b = loopSizeBtns[(size_t) k];
        b.setFitCaption (true);
        b.setTooltip ("Loop de este tamaño (otra vez: salir)"_u);
        b.onClick = [this, k] { setLoopSize (skinLoopSizes[(size_t) juce::jlimit (0, (int) skinLoopSizes.size() - 1, loopFirst + k)]); };
    }
    {
        const Icon icons[4] = { Icon::dot, Icon::playlist, Icon::loop, Icon::music };
        const char* tips[4] = { "Cue points", "Loops guardados", "Roll", "Sampler" };
        const PadMode modes[4] = { PadMode::hotCue, PadMode::savedLoop, PadMode::roll, PadMode::sampler };
        for (int k = 0; k < 4; ++k)
        {
            auto& b = padModeBtns[(size_t) k];
            b.setIcon (icons[k]);
            b.setStyle (Button::Style::ghost);
            b.setTooltip (tips[k]);
            const auto m = modes[k];
            b.onClick = [this, m] { setPadMode (m); };
        }
    }
    for (auto* c : std::initializer_list<juce::Component*> { &masterBtn, &cupBtn, &keySyncBtn, &syncOffBtn, &toStartBtn, &advBtn,
                                                             &keyDown, &keyUp, &auBtn, &maBtn, &activeBtn, &editGridBtn })
        addChildComponent (c);
    for (auto& b : loopSizeBtns) addChildComponent (b);
    for (auto& b : padModeBtns) addChildComponent (b);

    setPadMode (PadMode::hotCue);
}

namespace
{
    /** The gear of an FX row: the effect's two dials (level and its own parameter). */
    struct FxEditor : juce::Component
    {
        FxEditor (AudioEngine& e, int deck, int slot) : fx (e.deckFx (deck, slot))
        {
            const auto t = (BeatFx::Type) fx.type.load();
            const auto col = Theme::get().deckColour (deck);
            wet.setRange (0.0, 1.0);
            wet.setDefault (0.5);
            wet.setArcColour (col);
            wet.formatter = [] (double v) { return juce::String ((int) std::round (v * 100)) + "%"; };
            wet.bind ({ [this] { return (double) fx.wet.load(); }, [this] (double v) { fx.wet = (float) v; } });
            param.setLabel (BeatFx::paramName (t));
            param.setRange (0.0, 1.0);
            param.setDefault (0.5);
            param.setArcColour (col);
            param.setAlwaysShowValue (true);
            param.formatter = [t] (double v) { return BeatFx::paramText (t, (float) v); };
            param.bind ({ [this] { return (double) fx.param.load(); }, [this] (double v) { fx.param = (float) v; } });
            wet.syncFromEngine();
            param.syncFromEngine();
            addAndMakeVisible (wet);
            addAndMakeVisible (param);
            setSize (180, 96);
        }
        void resized() override
        {
            auto r = getLocalBounds().reduced (6);
            wet.setBounds (r.removeFromLeft (r.getWidth() / 2));
            param.setBounds (r);
        }
        BeatFx& fx;
        Knob wet { "LEVEL", false }, param { "BEAT", false };
    };
}

void DeckView::showFxEditor (int slot)
{
    auto& b = fxRows[(size_t) slot].edit;
    juce::CallOutBox::launchAsynchronously (std::make_unique<FxEditor> (engine, index, slot),
                                            getLocalArea (&b, b.getLocalBounds()), this);
}

void DeckView::showDeckOptions()
{
    juce::PopupMenu m;
    m.addSectionHeader ("DECK " + juce::String (index + 1));
    juce::PopupMenu range;
    for (double r : { 0.06, 0.08, 0.16, 0.5, 1.0 })
        range.addItem (juce::String::fromUTF8 ("±") + juce::String ((int) std::round (r * 100.0)) + "%", true,
                       std::abs (deck.getPitchRange() - r) < 1e-6, [this, r] { deck.setPitchRange (r); });
    m.addSubMenu ("Rango del pitch", range);
    m.addItem ("Editor de grilla (BPM y beat 1)", deck.hasTrack(), false, [this] { openGridEditor(); });
    m.addSeparator();
    m.addItem ("Reverse", deck.hasTrack(), deck.isReverse(), [this] { reverseBtn.triggerClick(); });
    m.addItem ("Brake", deck.hasTrack(), deck.isBraking(), [this] { brakeBtn.triggerClick(); });
    if (skin == Skin::serato)
    {
        m.addSeparator();
        m.addItem ("Key lock", true, deck.isKeyLock(), [this] { deck.setKeyLock (! deck.isKeyLock()); });
        m.addItem ("Quantize", true, deck.isQuantizeOn(), [this] { deck.setQuantize (! deck.isQuantizeOn()); });
    }
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&gridBtn));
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
    shownLook = -1;                 // the video deck uses smaller texts: re-apply the look's own afterwards
    jog.setVideo (on ? videoMixer : nullptr);
    // The pads become the video pads (two rows of four, as a clip deck); back to the previous page after.
    if (on) { padBeforeVideo = padMode; setPadMode (PadMode::video); }
    else if (padMode == PadMode::video) setPadMode (padBeforeVideo);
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
    // The clip already playing: pressing it again turns it off; the next press starts it from the top.
    if (videoMixer->playingPad (layer) == p) { videoMixer->stopLayer (layer); return; }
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
        // VIDEO: a loaded clip that is off is dim; only the one playing lights up.
        const bool dim = level == 1 || (padMode == PadMode::video && level == 2);
        b.setPadColour (level == 0 ? std::nullopt
                                  : std::optional { dim ? colour.withAlpha (0.4f) : colour });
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
                b.setButtonText (skin == Skin::rekordbox ? juce::String::charToString ((juce::juce_wchar) ('A' + p)) : n);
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
    loopToggle.setButtonText (vdjLayout || skin != Skin::none ? loopSizeLabel (loopSize) : "LOOP " + loopSizeLabel (loopSize));
    if (skin != Skin::none) refreshSkin();
    if (vdjLayout)
    {
        for (int k = 0; k < (int) fxRows.size(); ++k)
        {
            auto& row = fxRows[(size_t) k];
            auto& fx = engine.deckFx (index, k);
            if (const int t = fx.type.load(); t != row.lastType)
            {
                row.lastType = t;
                row.type.setButtonText (BeatFx::typeName ((BeatFx::Type) t));
            }
            if (row.type.getToggleState() != fx.enabled.load())
            {
                row.type.setToggleState (fx.enabled.load(), juce::dontSendNotification);
                repaint (sideLabels.empty() ? juce::Rectangle<int>() : sideLabels.front().first);
            }
            row.level.syncFromEngine();
        }
        if (! loopBarArea.isEmpty()) repaint (loopBarArea);
    }
    {
        const auto range = juce::String::fromUTF8 ("±") + juce::String ((int) std::round (deck.getPitchRange() * 100.0)) + "%";
        pitchRange.setButtonText (range);
        if (vdjLayout) userSlider.syncFromEngine();
    }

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

    // VirtualDJ view with the effects in the deck: its own arrangement (see layoutVirtualDj).
    vdjLayout = viewLayout == ViewLayout::virtualDj && deckFxRows && r.getWidth() >= 320 && r.getHeight() >= 240;
    // Traktor, rekordbox and Serato: each program's deck, when it fits.
    skin = Skin::none;
    if (! vdjLayout && r.getWidth() >= 360)
    {
        if (viewLayout == ViewLayout::traktor && r.getHeight() >= 200)        skin = Skin::traktor;
        else if (viewLayout == ViewLayout::rekordbox && r.getHeight() >= 170) skin = Skin::rekordbox;
        else if (viewLayout == ViewLayout::serato && r.getHeight() >= 110)    skin = Skin::serato;
    }
    applyLook (vdjLayout ? 1 : skin == Skin::traktor ? 2 : skin == Skin::rekordbox ? 3 : skin == Skin::serato ? 4 : 0);
    sideLabels.clear();
    loopBarArea = {};
    vdjSplitY = -1;
    pitchFrame = {};
    deckTab = {};
    if (skin != Skin::none)
    {
        pitchValueArea = {};
        padArea = {};
        if (skin == Skin::traktor)   return layoutTraktor (r);
        if (skin == Skin::rekordbox) return layoutRekordbox (r);
        return layoutSerato (r);
    }
    if (vdjLayout)
    {
        // The deck's letter in a tab on the outside of the track strip, as in VirtualDJ.
        auto top = r.withHeight ((dense ? 40 : 46) + Space::xs + (dense ? 22 : 28));
        deckTab = index % 2 == 0 ? top.removeFromLeft (24) : top.removeFromRight (24);
        if (index % 2 == 0) r.removeFromLeft (24 + Space::xs); else r.removeFromRight (24 + Space::xs);
        r = r.withY (getLocalBounds().reduced (Space::md, Space::sm).getY());
    }

    headerArea = r.removeFromTop (dense ? 40 : 46);
    // 1 | 3 / 2 | 4: next to the DECK label.
    for (int k = 0; k < 2; ++k)
        deckPick[(size_t) k].setBounds (headerArea.getX() + 48 + k * 24, headerArea.getY() - 1, 24, 16);
    r.removeFromTop (Space::xs);
    if (localWaveform.isVisible())
        localWaveform.setBounds (r.removeFromTop (juce::jlimit (40, 240, r.getHeight() / 5 + juce::jmax (0, r.getHeight() - 440) / 2)));
    overview.setBounds (r.removeFromTop (dense ? 22 : 28));
    r.removeFromTop (gap);

    for (auto& row : fxRows)
        for (auto* c : std::initializer_list<juce::Component*> { &row.type, &row.arrow, &row.level, &row.edit })
            c->setVisible (vdjLayout && ! videoMode);
    for (auto* c : std::initializer_list<juce::Component*> { &ejectBtn, &stopBtn, &userSlider, &pitchBack })
        c->setVisible (vdjLayout);
    pitchRange.setVisible (! vdjLayout);
    gridBtn.onClick = [this] { if (vdjLayout) showDeckOptions(); else openGridEditor(); };
    if (vdjLayout)
    {
        // The body uses the full width (the tab is only beside the track strip).
        const auto full = getLocalBounds().reduced (Space::md, Space::sm);
        if (videoMode)
            return layoutVideoDeck (r.withX (full.getX()).withWidth (full.getWidth()));
        return layoutVirtualDj (r.withX (full.getX()).withWidth (full.getWidth()));
    }
    jumpBack.setVisible (true);
    jumpFwd.setVisible (true);
    padPrev.setVisible (true);
    padNext.setVisible (true);
    for (auto* b : { &reverseBtn, &brakeBtn, &censorBtn }) b->setVisible (true);

    const bool serato = viewLayout == ViewLayout::serato;
    const bool sidePads = viewLayout == ViewLayout::virtualDj && r.getWidth() >= 400 && r.getHeight() >= 205;
    const int padRows = serato ? 1 : 2;
    // Pads grow with the deck (a large deck gets pads you can hit); without the jog, the room the platter
    // would take goes to the pads and the transport, so a small deck has no empty band in the middle.
    // Pads follow the deck's height (like the platter): smaller deck, smaller pads.
    int padRowH = juce::jlimit (22, serato ? 72 : 56, juce::jmin ((r.getHeight() - 150) / 3, r.getHeight() * 9 / 100));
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
        {
            // Key lock · SLIP (QUANTIZE is one switch for all decks, in the top bar).
            auto small = col.removeFromTop (Size::controlSm);
            const int sw = (small.getWidth() - Space::xs) / 2;
            keyLock.setBounds (small.removeFromLeft (sw));
            small.removeFromLeft (Space::xs);
            slip.setBounds (small);
            col.removeFromTop (Space::xs);
        }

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
        const int sw = (right.getWidth() - Space::xs) / 2;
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

void DeckView::layoutVirtualDj (juce::Rectangle<int> r)
{
    // As VirtualDJ's deck. Deck 1 / 3 (left of the mixer), left to right:
    //   [FX | three effects] [EXTRA | slider + 4 buttons] | platter | ▸ | pitch
    //   [PADS | page + 8 pads]  [LOOP | bar · ‹ size › · IN OUT]  | CUE · PLAY · SYNC
    // Deck 2 / 4 mirrors the columns (pitch at the left, next to the mixer; name strips on the right),
    // but inside each block everything reads the same way, and around the platter eject and stop stay
    // at the left, VINYL and SLIP at the top right. Small controls with air between them, as VirtualDJ.
    const bool left = index % 2 == 0;
    const int gap = 10, xs = 5;
    auto outerSide = [left] (juce::Rectangle<int>& a, int w) { return left ? a.removeFromLeft (w) : a.removeFromRight (w); };
    auto innerSide = [left] (juce::Rectangle<int>& a, int w) { return left ? a.removeFromRight (w) : a.removeFromLeft (w); };
    r.removeFromTop (4);

    // Platter and pitch: about 37 % of the deck. VIDEO: the deck's picture takes the platter's place, bigger.
    auto platter = innerSide (r, videoMode ? juce::jlimit (220, 680, r.getWidth() * 58 / 100)
                                           : juce::jlimit (200, 440, r.getWidth() * 37 / 100));
    innerSide (r, gap);

    const int labelW = 13;
    const int rowH = juce::jlimit (18, 24, (r.getHeight() - gap) / 6 - 2 * xs);
    // Rows in each half spread over the half's height (VirtualDJ keeps them evenly spaced).
    const int halfH = (r.getHeight() - gap) / 2;
    auto top = r.removeFromTop (halfH);
    r.removeFromTop (gap);
    vdjSplitY = top.getBottom() + gap / 2;
    auto bottom = r;
    const int smallW = juce::jlimit (80, 170, (top.getWidth() - 2 * labelW - 3 * xs) * 31 / 100);
    auto rowsIn = [rowH] (juce::Rectangle<int> area, int count)
    {
        // `count` rows of rowH, the free height shared between them.
        const int space = juce::jmax (4, (area.getHeight() - count * rowH) / juce::jmax (1, count));
        std::vector<juce::Rectangle<int>> rows;
        auto a = area.withTrimmedTop (space / 2);
        for (int i = 0; i < count; ++i) { rows.push_back (a.removeFromTop (rowH)); a.removeFromTop (space); }
        return rows;
    };

    // VIDEO: the effects go to the 3 FX row under the decks; EXTRA and LOOP share the top half
    // and the video pads get the whole bottom half.
    juce::Rectangle<int> videoLoop;
    {
        auto fx = top;
        juce::Rectangle<int> extra;
        if (videoMode)
        {
            extra = outerSide (fx, (fx.getWidth() - gap) / 2);
            outerSide (fx, gap);
            videoLoop = fx;
            fx = {};
        }
        else
        {
            sideLabels.push_back ({ outerSide (fx, labelW), "FX" });
            outerSide (fx, xs);
            extra = innerSide (fx, smallW + labelW + xs);
            innerSide (fx, gap);
        }
        sideLabels.push_back ({ outerSide (extra, labelW), "EXTRA" });
        outerSide (extra, xs);

        // Each effect: its name (clic = on / off) with the arrow for the list, the slider, the gear.
        const auto lines = rowsIn (fx, 3);
        for (int k = 0; k < (int) fxRows.size() && ! videoMode; ++k)
        {
            auto line = lines[(size_t) k];
            auto& row = fxRows[(size_t) k];
            auto name = line.removeFromLeft (juce::jlimit (80, 150, line.getWidth() * 44 / 100));
            row.arrow.setBounds (name.removeFromRight (rowH));
            name.removeFromRight (1);
            row.type.setBounds (name);
            row.edit.setBounds (line.removeFromRight (rowH));
            line.removeFromRight (gap);
            line.removeFromLeft (gap);
            row.level.setBounds (line.withSizeKeepingCentre (line.getWidth(), rowH));
        }

        // EXTRA: the key slider, then key lock and STEMS · CENSOR.
        const auto lines2 = rowsIn (extra, 3);
        userSlider.setBounds (lines2[0].reduced (lines2[0].getWidth() / 8, 0));
        const int bw = (extra.getWidth() - xs) / 2;
        auto pair = [&] (juce::Rectangle<int> line, Button& a, Button& b)
        {
            a.setBounds (line.removeFromLeft (bw));
            b.setBounds (line.withTrimmedLeft (xs));
            a.setVisible (true);
            b.setVisible (true);
        };
        keyLock.setBounds (lines2[1]);
        keyLock.setVisible (true);
        pair (lines2[2], stemsBtn, censorBtn);
        reverseBtn.setVisible (false);
        brakeBtn.setVisible (false);
    }

    {
        auto pads8 = bottom;
        sideLabels.push_back ({ outerSide (pads8, labelW), "PADS" });
        outerSide (pads8, xs);
        auto loop = videoMode ? videoLoop : innerSide (pads8, smallW + labelW + xs);
        if (! videoMode) innerSide (pads8, gap);
        sideLabels.push_back ({ outerSide (loop, labelW), "LOOP" });
        outerSide (loop, xs);

        // The page drop-down over pads 1 and 2. (VirtualDJ's arrows beside it change the page's
        // parameter; OpenMix's pages have none, so the page is chosen from the list only.)
        // VIDEO: the two rows of clips fill the half under the page (bigger, like a clip deck).
        auto lines = rowsIn (pads8, 3);
        if (videoMode)
        {
            auto a = pads8;
            lines[0] = a.removeFromTop (rowH);
            a.removeFromTop (xs);
            const int ph = (a.getHeight() - xs) / 2;
            lines[1] = a.removeFromTop (ph);
            a.removeFromTop (xs);
            lines[2] = a.withHeight (ph);
        }
        const int pw = (pads8.getWidth() - 3 * xs) / 4;
        padPageBtn.tint = Theme::get().deckColour (deck.getIndex());
        padPageBtn.setBounds (lines[0].withWidth (juce::jmax (110, 2 * pw + xs)));
        padPrev.setVisible (false);
        padNext.setVisible (false);
        for (int row = 0; row < 2; ++row)
        {
            auto line = lines[(size_t) row + 1];
            for (int c = 0; c < 4; ++c)
            {
                pads[(size_t) (row * 4 + c)]->setBounds (c == 3 ? line : line.removeFromLeft (pw));
                line.removeFromLeft (xs);
            }
        }

        // LOOP: the bar with its dot, ‹ size › (clic on the size = auto loop of that many beats), IN and OUT.
        const auto ll = rowsIn (loop, 3);
        loopBarArea = ll[0];
        auto sizeRow = ll[1];
        // VIDEO: a narrower LOOP block, so the arrows shrink and the size keeps its room.
        const int aw = videoMode ? juce::jmin (rowH, (sizeRow.getWidth() - 2) / 3) : rowH + 4;
        loopHalf.setBounds (sizeRow.removeFromLeft (aw));
        loopDouble.setBounds (sizeRow.removeFromRight (aw));
        loopToggle.setIcon (Icon::none);
        loopToggle.setBounds (sizeRow.reduced (videoMode ? 1 : xs, 0));
        auto io = ll[2];
        const int iw = (io.getWidth() - xs) / 2;
        loopIn.setBounds (io.removeFromLeft (iw));
        loopOut.setBounds (io.withTrimmedLeft (xs));
        jumpBack.setVisible (false);
        jumpFwd.setVisible (false);
    }

    // Platter side.
    {
        auto p = platter;
        // Pitch next to the mixer, in its frame: "+0.0" on top, the fader, − and + under the frame.
        auto pitchCol = innerSide (p, videoMode ? 52 : 40);
        if (videoMode)
        {
            // VIDEO: SYNC under the pitch and its − +, CUE · PLAY under the picture.
            sync.setBounds (pitchCol.removeFromBottom (rowH + 4));
            pitchCol.removeFromBottom (xs);
        }
        auto bendRow = pitchCol.removeFromBottom (rowH);
        bendDown.setBounds (bendRow.removeFromLeft (bendRow.getWidth() / 2 - 2));
        bendUp.setBounds (bendRow.withTrimmedLeft (4));
        pitchCol.removeFromBottom (xs);
        pitchFrame = pitchCol;
        auto pf = pitchCol.reduced (3);
        pitchValueArea = pf.removeFromTop (20);
        pf.removeFromTop (xs);
        pitch.setBounds (pf.reduced (7, 2));
        pitchZero.setBounds ({});
        // The small arrow outside the middle of the pitch: back to 0 % gradually.
        auto arrowCol = innerSide (p, 14);
        pitchBack.setIcon (left ? Icon::chevronRight : Icon::chevronLeft);
        pitchBack.setBounds (arrowCol.withSizeKeepingCentre (14, 20).withY (pitch.getBounds().getCentreY() - 10));
        innerSide (p, xs);

        // CUE · PLAY · SYNC under the platter, compact; the deck's options (gear) beside them.
        auto transport = p.removeFromBottom (rowH + 4);
        p.removeFromBottom (videoMode ? xs : gap);
        auto gear = outerSide (transport, 16);
        gridBtn.setBounds (gear.withSizeKeepingCentre (16, 16));
        if (videoMode)
        {
            const int tw = juce::jmin (90, (transport.getWidth() - xs) / 2);
            auto t = transport.withSizeKeepingCentre (2 * tw + xs, transport.getHeight());
            cue.setBounds (t.removeFromLeft (tw));
            t.removeFromLeft (xs);
            play.setBounds (t);
        }
        else
        {
            const int tw = juce::jmin (64, (transport.getWidth() - 2 * xs) / 3);
            auto t = transport.withSizeKeepingCentre (3 * tw + 2 * xs, transport.getHeight());
            cue.setBounds (t.removeFromLeft (tw));
            t.removeFromLeft (xs);
            play.setBounds (t.removeFromLeft (tw));
            t.removeFromLeft (xs);
            sync.setBounds (t);
        }

        // Around the platter: eject top left, stop bottom left, VINYL and SLIP top right (both decks).
        const int cw = 40, ch = 15, bs = 20;
        ejectBtn.setBounds (p.getX(), p.getY(), bs, bs);
        stopBtn.setBounds (p.getX(), p.getBottom() - bs, bs, bs);
        vinylBtn.setBounds (p.getRight() - cw, p.getY(), cw, ch);
        slip.setBounds (p.getRight() - cw, p.getY() + ch + 3, cw, ch);
        vinylBtn.setVisible (true);
        slip.setButtonText ("SLIP");

        if (videoMode)
        {
            // The deck's picture as large as fits (16:9, plus its progress bar), under VINYL and SLIP.
            auto v = p.withTrimmedTop (2 * ch + 2 * xs);
            const int w = juce::jmin (v.getWidth(), (v.getHeight() - 8) * 16 / 9);
            jog.setBounds (v.withSizeKeepingCentre (w, juce::jmin (v.getHeight(), w * 9 / 16 + 8)).withY (v.getBottom() - juce::jmin (v.getHeight(), w * 9 / 16 + 8)));
        }
        else
        {
            const int d = juce::jmin (p.getWidth() - 2 * (bs + 4), p.getHeight());
            jog.setBounds (juce::Rectangle<int> (d, d).withCentre (p.getCentre()));
        }
    }
}

void DeckView::layoutVideoDeck (juce::Rectangle<int> r)
{
    // VIDEO (OpenMix view). The deck's picture comes first: as wide as the deck allows.
    // Next to the mixer, one column: the pitch beside the picture and, under it, CUE over PLAY (the big ones).
    // Under the picture, from the outside in: the video pads (2 × 4) and the small buttons
    // (SYNC · key lock / SLIP · VINYL · STEMS / ‹ loop › / IN · OUT).
    const bool left = index % 2 == 0;
    const int gap = 6, xs = 3;
    juce::ignoreUnused (left);
    auto innerSide = [left] (juce::Rectangle<int>& a, int w) { return left ? a.removeFromRight (w) : a.removeFromLeft (w); };
    r.removeFromTop (2);
    for (auto* c : std::initializer_list<juce::Component*> { &userSlider, &censorBtn, &ejectBtn, &stopBtn, &jumpBack, &jumpFwd,
                                                             &padPrev, &padNext, &reverseBtn, &brakeBtn, &pitchBack })
        c->setVisible (false);
    for (auto* c : std::initializer_list<juce::Component*> { &keyLock, &slip, &vinylBtn, &stemsBtn, &padPageBtn, &cue, &play, &sync })
        c->setVisible (true);
    for (auto* b : { &sync, &keyLock, &slip, &vinylBtn, &stemsBtn, &loopIn, &loopOut, &loopToggle })
        b->setTextType (Type::micro, Weight::bold);
    vinylBtn.setIcon (Icon::none);
    cue.setTextType (Type::label, Weight::bold);

    // The column next to the mixer, and the picture beside it.
    auto column = innerSide (r, juce::jlimit (54, 76, r.getWidth() / 8));
    innerSide (r, gap);
    const int minControls = juce::jmax (92, r.getHeight() * 28 / 100);   // pads and buttons keep a share on big screens
    const int pw = juce::jmin (r.getWidth(), (r.getHeight() - minControls - gap - 6) * 16 / 9);
    const int ph = pw * 9 / 16 + 6;                              // + its progress bar
    auto picture = r.removeFromTop (ph);
    jog.setBounds (picture.withSizeKeepingCentre (pw, ph));
    r.removeFromTop (gap);
    auto controls = r;

    // Pitch over the picture's height; CUE and PLAY under it, as tall as the controls.
    {
        auto pitchCol = column.removeFromTop (ph);
        column.removeFromTop (gap);
        auto bendRow = pitchCol.removeFromBottom (18);
        bendDown.setBounds (bendRow.removeFromLeft (bendRow.getWidth() / 2 - 2));
        bendUp.setBounds (bendRow.withTrimmedLeft (4));
        pitchCol.removeFromBottom (xs);
        pitchFrame = pitchCol;
        auto pf = pitchCol.reduced (3);
        pitchValueArea = pf.removeFromTop (18);
        pf.removeFromTop (xs);
        pitch.setBounds (pf.withSizeKeepingCentre (juce::jmin (pf.getWidth(), 26), pf.getHeight()).reduced (0, 2));
        pitchZero.setBounds ({});
        column.removeFromTop (16 + xs);                          // level with the pads (under the page selector)
        const int th = (column.getHeight() - xs) / 2;
        cue.setBounds (column.removeFromTop (th));
        column.removeFromTop (xs);
        play.setBounds (column);
    }

    {
        auto c = controls;
        // The small buttons, locked to the pads (from the top of the first row to the bottom of the second):
        // one column, one above the other; on short decks two columns of four lines so they stay readable.
        const int padsH = c.getHeight() - 16 - xs;
        const bool twoCols = (padsH - 6 * 2) / 7 < 13;
        auto small = innerSide (c, twoCols ? juce::jlimit (84, 120, c.getWidth() * 24 / 100)
                                           : juce::jlimit (56, 78, c.getWidth() * 15 / 100));
        innerSide (c, gap);
        auto pads8 = c;
        small.removeFromTop (16 + xs);
        slip.setButtonText ("SLIP");
        const int sg = 2;
        auto loopLine = [&] (juce::Rectangle<int> l3)
        {
            gridBtn.setBounds ({});
            const int aw = juce::jmin (juce::jmax (12, l3.getHeight()), l3.getWidth() / 4);
            loopHalf.setBounds (l3.removeFromLeft (aw));
            loopDouble.setBounds (l3.removeFromRight (aw));
            loopToggle.setIcon (Icon::none);
            loopToggle.setBounds (l3.reduced (1, 0));
        };
        auto pair = [sg] (juce::Rectangle<int> l, juce::Component& a, juce::Component& b)
        {
            a.setBounds (l.removeFromLeft ((l.getWidth() - sg) / 2));
            l.removeFromLeft (sg);
            b.setBounds (l);
        };
        const int nRows = twoCols ? 4 : 7;
        const int lineH = juce::jmax (8, (small.getHeight() - (nRows - 1) * sg) / nRows);
        auto rowsArea = small;
        auto take = [&] (bool last = false)
        {
            auto l = last ? rowsArea : rowsArea.removeFromTop (lineH);
            rowsArea.removeFromTop (sg);
            return l;
        };
        if (twoCols)
        {
            pair (take(), sync, keyLock);
            pair (take(), slip, vinylBtn);
            {
                auto l = take();
                stemsBtn.setBounds (l.removeFromLeft ((l.getWidth() - sg) / 2));
                l.removeFromLeft (sg);
                loopLine (l);
            }
            pair (take (true), loopIn, loopOut);
        }
        else
        {
            for (auto* b : std::initializer_list<juce::Component*> { &sync, &keyLock, &slip, &vinylBtn, &stemsBtn })
                b->setBounds (take());
            loopLine (take());
            pair (take (true), loopIn, loopOut);
        }

        // Video pads: the page on top, then two rows of four, as big as the room allows.
        padPageBtn.tint = Theme::get().deckColour (deck.getIndex());
        auto pageRow = pads8.removeFromTop (16);
        padPageBtn.setBounds (pageRow.withWidth (juce::jmin (pageRow.getWidth(), 120)));
        pads8.removeFromTop (xs);
        const int rh = (pads8.getHeight() - xs) / 2;
        const int cw = (pads8.getWidth() - 3 * xs) / 4;
        for (int rr = 0; rr < 2; ++rr)
        {
            auto line = rr == 1 ? pads8 : pads8.removeFromTop (rh);
            pads8.removeFromTop (xs);
            for (int k = 0; k < 4; ++k)
            {
                pads[(size_t) (rr * 4 + k)]->setBounds (k == 3 ? line : line.removeFromLeft (cw));
                line.removeFromLeft (xs);
            }
        }
    }
    loopBarArea = {};
    vdjSplitY = -1;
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
    if (skin != Skin::none)
    {
        paintSkin (g);
        g.setColour (colour (Col::line));
        g.fillRect (getLocalBounds().removeFromBottom (1));
        return;
    }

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

    if (vdjLayout)
    {
        if (! deckTab.isEmpty())
        {
            g.setColour (deckCol.withAlpha (0.85f));
            g.fillRoundedRectangle (deckTab.toFloat(), 3.0f);
            Text::draw (g, juce::String::charToString ((juce::juce_wchar) ('A' + index)), deckTab.toFloat(),
                        font (Type::title, Weight::bold), colour (Col::bgPanel), juce::Justification::centred);
        }
        if (! pitchFrame.isEmpty())
        {
            g.setColour (colour (Col::line));
            g.drawRoundedRectangle (pitchFrame.toFloat().reduced (0.5f), 5.0f, 1.0f);
        }
        // The name strips of FX, EXTRA, PADS and LOOP (read upwards), with their dot.
        for (const auto& [area, name] : sideLabels)
        {
            const auto a = area.toFloat();
            g.setColour (colour (Col::bgRaised));
            g.fillRoundedRectangle (a, 3.0f);
            bool lit = false;
            if (name == "FX")
                for (int k = 0; k < AudioEngine::numDeckFx; ++k) lit = lit || engine.deckFx (index, k).enabled.load();
            if (name == "LOOP") lit = deck.isLoopActive();
            const auto dot = juce::Rectangle<float> (6.0f, 6.0f).withCentre ({ a.getCentreX(), a.getBottom() - 9.0f });
            g.setColour (lit ? deckCol : colour (Col::textDisabled));
            g.fillEllipse (dot);
            juce::Graphics::ScopedSaveState state (g);
            g.addTransform (juce::AffineTransform::rotation (-juce::MathConstants<float>::halfPi, a.getCentreX(), a.getCentreY()));
            const auto text = juce::Rectangle<float> (a.getHeight() - 16.0f, a.getWidth()).withCentre (a.getCentre()).translated (6.0f, 0.0f);
            Text::draw (g, name, text, font (Type::micro, Weight::bold), colour (Col::textTertiary), juce::Justification::centred);
        }
        if (vdjSplitY > 0 && ! sideLabels.empty())
        {
            int x0 = getWidth(), x1 = 0;
            for (const auto& l : sideLabels) { x0 = juce::jmin (x0, l.first.getX()); x1 = juce::jmax (x1, l.first.getRight()); }
            for (auto* c : std::initializer_list<juce::Component*> { &fxRows[0].edit, &keyLock, &censorBtn, &stemsBtn, &fxRows[0].type, &loopIn, &loopOut })
                if (c->isVisible()) { x0 = juce::jmin (x0, c->getX()); x1 = juce::jmax (x1, c->getRight()); }
            g.setColour (colour (Col::line));
            g.fillRect (x0, vdjSplitY, x1 - x0, 1);
            // And the line between the blocks and the platter.
            const int xv = index % 2 == 0 ? x1 + Space::sm / 2 : x0 - Space::sm / 2 - 1;
            int y0 = getHeight(), y1 = 0;
            for (const auto& l : sideLabels) { y0 = juce::jmin (y0, l.first.getY()); y1 = juce::jmax (y1, l.first.getBottom()); }
            g.fillRect (xv, y0, 1, y1 - y0);
        }
        // LOOP indicator: a dot and a bar, lit while a loop plays (the bar fills through the loop).
        if (! loopBarArea.isEmpty())
        {
            auto lb = loopBarArea.toFloat().reduced (2.0f, 0.0f);
            const bool on = deck.isLoopActive();
            const auto dot = (index % 2 == 0 ? lb.removeFromLeft (lb.getHeight()) : lb.removeFromRight (lb.getHeight())).withSizeKeepingCentre (9.0f, 9.0f);
            g.setColour (on ? deckCol : colour (Col::textDisabled));
            g.fillEllipse (dot);
            auto bar = lb.withSizeKeepingCentre (lb.getWidth() * 0.6f, 6.0f);
            g.setColour (colour (Col::bgRaised));
            g.fillRoundedRectangle (bar, 2.5f);
            if (on)
            {
                const double len = deck.getLoopEnd() - deck.getLoopStart();
                const float f = len > 0.0 ? (float) juce::jlimit (0.0, 1.0, (deck.getPosition() - deck.getLoopStart()) / len) : 1.0f;
                g.setColour (deckCol);
                g.fillRoundedRectangle (bar.withWidth (juce::jmax (5.0f, bar.getWidth() * f)), 2.5f);
            }
        }
        // Pitch in a box over the fader, as "+0.0".
        if (! pitchValueArea.isEmpty())
        {
            const auto a = pitchValueArea.toFloat();
            g.setColour (colour (Col::bgRaised));
            g.fillRoundedRectangle (a, 4.0f);
            const auto pct = deck.getPitch() * 100.0;
            Text::drawTabular (g, (pct >= 0 ? "+" : "") + juce::String (pct, 1), a, font (Type::label, Weight::semibold),
                               std::abs (pct) > 0.05 ? deckCol : colour (Col::textPrimary), juce::Justification::centred);
        }
    }
    // Pitch value under the fader
    else if (! pitchValueArea.isEmpty())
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

    if (! dragArea.isEmpty())
    {
        g.setColour (Theme::get().deckColour (index).withAlpha (0.18f));
        g.fillRect (dragArea);
        g.setColour (Theme::get().deckColour (index));
        g.drawRect (dragArea, 2);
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

int DeckView::padAt (juce::Point<int> at) const
{
    for (int p = 0; p < 8; ++p)
        if (pads[(size_t) p]->isVisible() && pads[(size_t) p]->getBounds().contains (at)) return p;
    return -1;
}

juce::Rectangle<int> DeckView::dropArea (juce::Point<int> at, bool clips) const
{
    // A video or picture over a video pad lands on that pad; anything else loads the deck
    // (with VIDEO on, shown on the deck's picture).
    if (clips && padMode == PadMode::video && videoMixer != nullptr)
        if (const int p = padAt (at); p >= 0) return pads[(size_t) p]->getBounds();
    if (videoMode && jog.isVisible()) return jog.getBounds();
    return getLocalBounds();
}

void DeckView::fileDragMove (const juce::StringArray& files, int x, int y)
{
    bool clips = false, audio = false;
    for (auto& f : files)
    {
        clips = clips || VideoMixer::isClipFile (juce::File (f));
        audio = audio || Library::isAudioFile (juce::File (f));
    }
    auto a = dropArea ({ x, y }, clips);
    if (padAt ({ x, y }) < 0 || ! clips || padMode != PadMode::video)
        if (! audio) a = {};                                          // a picture can only go to a pad
    setDragArea (a);
}

void DeckView::filesDropped (const juce::StringArray& files, int x, int y)
{
    setDragArea ({});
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
    setDragArea ({});
    if (onLoadRequest)
        onLoadRequest (juce::File (d.description.toString().fromFirstOccurrenceOf ("track:", false, false)));
}


//==============================================================================
// Traktor, rekordbox and Serato views: each program's deck with its controls where that program has them.

void DeckView::showOnly (std::initializer_list<juce::Component*> list, bool withPads)
{
    std::vector<juce::Component*> all { &overview, &jog, &sync, &cue, &play, &keyLock, &slip, &pitch, &pitchRange, &pitchZero,
                                        &bendDown, &bendUp, &loopHalf, &loopDouble, &loopToggle, &loopIn, &loopOut, &jumpBack, &jumpFwd,
                                        &reverseBtn, &brakeBtn, &censorBtn, &gridBtn, &vinylBtn, &stemsBtn, &padPageBtn, &padPrev, &padNext,
                                        &deckPick[0], &deckPick[1], &ejectBtn, &stopBtn, &userSlider, &pitchBack, &masterBtn, &cupBtn,
                                        &keySyncBtn, &syncOffBtn, &toStartBtn, &advBtn, &keyDown, &keyUp, &auBtn, &maBtn, &activeBtn, &editGridBtn };
    for (auto& b : loopSizeBtns) all.push_back (&b);
    for (auto& b : padModeBtns) all.push_back (&b);
    for (auto& row : fxRows) for (auto* c : std::initializer_list<juce::Component*> { &row.type, &row.arrow, &row.level, &row.edit }) all.push_back (c);
    for (auto* c : all) if (std::find (list.begin(), list.end(), c) == list.end()) c->setVisible (false);
    for (auto* c : list) c->setVisible (true);
    for (auto& p : pads) p->setVisible (withPads);
}

void DeckView::applyLook (int look)
{
    if (look == shownLook) return;
    const int before = shownLook;
    shownLook = look;
    const bool sk = look >= 2;
    loopHalf.setButtonText (look == 0 ? "½"_u : juce::String());
    loopHalf.setIcon (look == 0 ? Icon::none : Icon::chevronLeft);
    loopDouble.setButtonText (look == 0 ? "2×"_u : juce::String());
    loopDouble.setIcon (look == 0 ? Icon::none : Icon::chevronRight);
    const auto small = look == 0 ? Type::label : Type::caption;
    for (auto* b : { &cue, &sync, &quantize, &loopIn, &loopOut, &stemsBtn, &censorBtn, &masterBtn, &cupBtn, &keySyncBtn, &syncOffBtn,
                     &auBtn, &maBtn, &activeBtn, &editGridBtn, &keyLock, &reverseBtn })
        b->setTextType (small, Weight::semibold);
    for (auto& b : loopSizeBtns) b.setTextType (Type::caption, Weight::semibold);
    loopToggle.setTextType (look == 3 ? Type::title : small, Weight::bold);
    for (auto& pad : pads) pad->setTextType (small, Weight::bold);
    for (auto* b : { &vinylBtn, &slip }) b->setTextType (look == 0 ? Type::label : Type::micro, Weight::bold);
    vinylBtn.setIcon (look == 0 ? Icon::jog : Icon::none);
    gridBtn.setIcon (look == 0 ? Icon::waveform : look == 2 ? Icon::music : look == 4 ? Icon::chevronDown : Icon::settings);
    gridBtn.setButtonText (look == 0 ? juce::String ("GRID") : juce::String());
    gridBtn.setStyle (look == 0 ? Button::Style::standard : Button::Style::ghost);
    slip.setButtonText (look == 2 ? "FLX" : "SLIP");
    reverseBtn.setIcon (look == 2 ? Icon::none : Icon::reverse);
    censorBtn.setButtonText (look == 4 ? juce::String() : juce::String ("CENSOR"));
    play.setIcon (sk ? Icon::play : Icon::playPause);
    keyLock.setIcon (look == 3 ? Icon::none : Icon::lock);
    keyLock.setButtonText (look == 3 ? "MT" : "");
    sync.setButtonText (look == 3 ? "BEAT SYNC" : "SYNC");
    sync.setFitCaption (look == 3);
    bendDown.setIcon (look == 2 ? Icon::chevronLeft : Icon::minus);
    bendUp.setIcon (look == 2 ? Icon::chevronRight : Icon::plus);
    pitchBack.setButtonText (look == 4 ? "R" : "");
    if (look == 4) pitchBack.setIcon (Icon::none);
    jog.setFace (look == 3 ? 1 : look == 4 ? 2 : 0);
    loopFirst = look == 2 ? 6 : 2;
    gridBtn.onClick = [this, look]
    {
        if (look == 1 || look == 4) showDeckOptions();
        else openGridEditor();
    };
    // Traktor and Serato: the arrows beside the loop sizes show smaller or larger sizes.
    if (look == 2 || look == 4)
    {
        const int shownSizes = look == 2 ? 3 : 8;
        loopHalf.onClick = [this] { loopFirst = juce::jmax (0, loopFirst - 1); refreshSkin(); };
        loopDouble.onClick = [this, shownSizes] { loopFirst = juce::jmin ((int) skinLoopSizes.size() - shownSizes, loopFirst + 1); refreshSkin(); };
    }
    else
    {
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
    }
    lastHeaderKey.clear();

    // Back to OpenMix's or VirtualDJ's deck after a program's: everything they show by default.
    if (look <= 1 && before >= 2)
    {
        showOnly ({ &overview, &sync, &cue, &play, &keyLock, &slip, &pitch, &pitchRange, &pitchZero, &bendDown, &bendUp,
                    &loopHalf, &loopDouble, &loopToggle, &loopIn, &loopOut, &jumpBack, &jumpFwd, &reverseBtn, &brakeBtn, &censorBtn,
                    &gridBtn, &vinylBtn, &stemsBtn, &padPageBtn, &padPrev, &padNext, &deckPick[0], &deckPick[1] }, true);
        jog.setVisible (showJog);
    }
}

void DeckView::setLoopSize (double beats)
{
    if (! deck.hasTrack()) return;
    if (deck.isLoopActive() && std::abs (deck.getLoopBeats() - beats) < 1.0e-6) { deck.exitLoop(); return; }
    if (deck.isLoopActive()) deck.exitLoop();
    deck.setAutoLoopSize (beats);
    deck.setAutoLoop (beats);
}

void DeckView::layoutTraktor (juce::Rectangle<int> r)
{
    // As Traktor's track deck (both decks alike, tempo fader on the right):
    //   cover · title / artist / album · time · BPM · letter
    //   SYNC MASTER · phase meter · nudge ◀ ▶
    //   the waveform with the tempo fader beside it
    //   |◀ · overview · grid
    //   ▶ CUE CUP FLX REV · ‹ 2 4 8 › · IN OUT ACTIVE · ˅ (the pads, under it when open)
    const int xs = 3;
    auto head = r.removeFromTop (dense ? 44 : 54);
    headerArea = head;
    skinLetter = head.removeFromRight (28);
    head.removeFromRight (xs);
    skinBpm = head.removeFromRight (66);
    head.removeFromRight (3 * xs);
    skinTime = head.removeFromRight (62);
    head.removeFromRight (3 * xs);
    skinArt = head.removeFromLeft (head.getHeight()).reduced (3);
    head.removeFromLeft (3 * xs);
    skinTitle = head;
    r.removeFromTop (xs);

    auto row = r.removeFromTop (20);
    const int sw = juce::jlimit (44, 64, row.getWidth() / 9);
    sync.setBounds (row.removeFromLeft (sw));
    row.removeFromLeft (2);
    masterBtn.setBounds (row.removeFromLeft (sw));
    row.removeFromLeft (10);
    bendUp.setBounds (row.removeFromRight (34));
    row.removeFromRight (2);
    bendDown.setBounds (row.removeFromRight (34));
    row.removeFromRight (10);
    skinPhase = row.reduced (0, 6);
    r.removeFromTop (xs + 1);

    auto bottom = r.removeFromBottom (24);
    r.removeFromBottom (xs + 1);
    juce::Rectangle<int> padsRow;
    if (skinPadsOpen) { padsRow = r.removeFromBottom (30); r.removeFromBottom (xs + 1); }
    auto ovRow = r.removeFromBottom (24);
    r.removeFromBottom (xs + 1);
    toStartBtn.setBounds (ovRow.removeFromLeft (22));
    gridBtn.setBounds (ovRow.removeFromRight (24));
    overview.setBounds (ovRow.reduced (3, 0));

    auto fader = r.removeFromRight (30);
    r.removeFromRight (xs);
    localWaveform.setBounds (r);
    pitch.setBounds (fader.reduced (5, 0));

    const int bw = juce::jlimit (26, 46, bottom.getWidth() / 15);
    auto take = [&bottom] (Button& b, int w) { b.setBounds (bottom.removeFromLeft (w)); bottom.removeFromLeft (2); };
    auto takeR = [&bottom] (Button& b, int w) { b.setBounds (bottom.removeFromRight (w)); bottom.removeFromRight (2); };
    take (play, bw + 8);
    take (cue, bw);
    take (cupBtn, bw);
    take (slip, bw);
    take (reverseBtn, bw);
    bottom.removeFromLeft (8);
    takeR (advBtn, 22);
    bottom.removeFromRight (6);
    takeR (activeBtn, bw + 14);
    takeR (loopOut, bw);
    takeR (loopIn, bw);
    bottom.removeFromRight (8);
    const int lw = juce::jmax (16, juce::jmin (bw, (bottom.getWidth() - 2 * 18 - 8) / 3));
    auto lp = bottom.withSizeKeepingCentre (juce::jmin (bottom.getWidth(), 2 * 18 + 3 * lw + 8), bottom.getHeight());
    loopHalf.setBounds (lp.removeFromLeft (18));
    lp.removeFromLeft (2);
    loopDouble.setBounds (lp.removeFromRight (18));
    lp.removeFromRight (2);
    for (int k = 0; k < 3; ++k)
    {
        loopSizeBtns[(size_t) k].setBounds (k == 2 ? lp : lp.removeFromLeft (lw));
        lp.removeFromLeft (2);
    }

    if (skinPadsOpen)
    {
        padPageBtn.tint = Theme::get().deckColour (deck.getIndex());
        padPageBtn.setBounds (padsRow.removeFromLeft (juce::jmin (130, padsRow.getWidth() / 4)));
        padsRow.removeFromLeft (4);
        const int pw = (padsRow.getWidth() - 7 * 3) / 8;
        for (int p = 0; p < 8; ++p) { pads[(size_t) p]->setBounds (p == 7 ? padsRow : padsRow.removeFromLeft (pw)); padsRow.removeFromLeft (3); }
    }
    showOnly ({ &sync, &masterBtn, &bendDown, &bendUp, &toStartBtn, &gridBtn, &overview, &pitch, &play, &cue, &cupBtn, &slip, &reverseBtn,
                &advBtn, &activeBtn, &loopOut, &loopIn, &loopHalf, &loopDouble, &loopSizeBtns[0], &loopSizeBtns[1], &loopSizeBtns[2],
                skinPadsOpen ? (juce::Component*) &padPageBtn : (juce::Component*) &toStartBtn }, skinPadsOpen);
    localWaveform.setVisible (true);
    refreshSkin();
}

void DeckView::layoutRekordbox (juce::Rectangle<int> r)
{
    // As rekordbox's performance deck:
    //   number · cover · title / artist  BPM · time · KEY SYNC ‹ ±0 › · BEAT SYNC / MASTER
    //   the overview
    //   pads A–H (two columns) with the page under them · loop (size, ‹ ›, AU MA) · CUE PLAY · platter · SLIP Q MT
    // Deck 2 has the pads and the loop on its right; around the platter it reads the same way.
    const bool left = index % 2 == 0;
    auto head = r.removeFromTop (dense ? 40 : 46);
    headerArea = head;
    skinNum = head.removeFromLeft (12);
    auto bs = head.removeFromRight (66);
    sync.setBounds (bs.removeFromTop (bs.getHeight() / 2 + 2).reduced (0, 1));
    masterBtn.setBounds (bs.withTrimmedTop (3).reduced (0, 1));
    head.removeFromRight (8);
    auto ks = head.removeFromRight (88);
    keySyncBtn.setBounds (ks.removeFromTop (ks.getHeight() / 2).reduced (0, 1));
    keyDown.setBounds (ks.removeFromLeft (20));
    keyUp.setBounds (ks.removeFromRight (20));
    skinKey = ks;
    head.removeFromRight (8);
    skinArt = head.removeFromLeft (head.getHeight()).reduced (2);
    head.removeFromLeft (8);
    skinTitle = head;
    r.removeFromTop (3);
    overview.setBounds (r.removeFromTop (dense ? 26 : 34));
    r.removeFromTop (6);

    auto body = r;
    auto inner = [left] (juce::Rectangle<int>& a, int w) { return left ? a.removeFromRight (w) : a.removeFromLeft (w); };
    auto pitchCol = inner (body, 24);
    pitch.setBounds (pitchCol.reduced (4, 0));
    inner (body, 6);

    const int jd = juce::jlimit (60, 230, juce::jmin (body.getHeight(), body.getWidth() * 34 / 100));
    const int colW = juce::jlimit (30, 46, jd / 4);
    auto group = inner (body, colW + 6 + jd + 6 + colW);
    auto cp = group.removeFromLeft (colW);
    group.removeFromLeft (6);
    auto jogArea = group.removeFromLeft (jd);
    group.removeFromLeft (6);
    auto sq = group;
    const int bd = juce::jmin (colW, (cp.getHeight() - 8) / 3);
    play.setBounds (cp.removeFromBottom (bd).withSizeKeepingCentre (bd, bd));
    cp.removeFromBottom (8);
    cue.setBounds (cp.removeFromBottom (bd).withSizeKeepingCentre (bd, bd));
    jog.setBounds (jogArea.withSizeKeepingCentre (jd, jd));
    const int sh = 20;
    slip.setBounds (sq.removeFromTop (sh));
    keyLock.setBounds (sq.removeFromBottom (sh));
    inner (body, 10);

    auto loopB = inner (body, 78);
    inner (body, 10);
    {
        // A compact block, centred in the height next to the jog (never stretched).
        const int rh = juce::jlimit (18, 26, (loopB.getHeight() - 2 * 6) / 3);
        auto lb = loopB.withSizeKeepingCentre (loopB.getWidth(), juce::jmin (loopB.getHeight(), 3 * rh + 3 * 6 + 20));
        auto top = lb.removeFromTop (rh + 6);
        lb.removeFromTop (6);
        auto arrows = lb.removeFromTop (rh);
        auto modes = lb.removeFromBottom (juce::jmin (20, lb.getHeight()));
        if (rbManual)
        {
            loopIn.setBounds (top.removeFromLeft (top.getWidth() / 2 - 1));
            loopOut.setBounds (top.withTrimmedLeft (2));
        }
        else
            loopToggle.setBounds (top);
        loopHalf.setBounds (arrows.removeFromLeft (arrows.getWidth() / 2 - 1));
        loopDouble.setBounds (arrows.withTrimmedLeft (2));
        auBtn.setBounds (modes.removeFromLeft (modes.getWidth() / 2 - 1));
        maBtn.setBounds (modes.withTrimmedLeft (2));
    }

    auto pageRow = body.removeFromBottom (22);
    body.removeFromBottom (4);
    padPageBtn.tint = Theme::get().deckColour (deck.getIndex());
    const int pageW = juce::jmin (120, pageRow.getWidth());
    padPageBtn.setBounds (left ? pageRow.withWidth (pageW) : pageRow.withTrimmedLeft (pageRow.getWidth() - pageW));
    const int pw = (body.getWidth() - 3) / 2, ph = juce::jmin (48, (body.getHeight() - 3 * 3) / 4);
    body = body.withSizeKeepingCentre (body.getWidth(), ph * 4 + 9);
    for (int p = 0; p < 8; ++p)
        pads[(size_t) p]->setBounds (body.getX() + (p / 4) * (pw + 3), body.getY() + (p % 4) * (ph + 3), pw, ph);
    loopToggle.setIcon (Icon::none);

    showOnly ({ &sync, &masterBtn, &keySyncBtn, &keyDown, &keyUp, &overview, &pitch, &play, &cue, &jog, &slip, &keyLock,
                rbManual ? (juce::Component*) &loopIn : (juce::Component*) &loopToggle, rbManual ? (juce::Component*) &loopOut : (juce::Component*) &loopToggle,
                &loopHalf, &loopDouble, &auBtn, &maBtn, &padPageBtn }, true);
    localWaveform.setVisible (false);
    refreshSkin();
}

void DeckView::layoutSerato (juce::Rectangle<int> r)
{
    // As Serato DJ Pro's deck (2 decks, Extended): from the outside in,
    //   deck numbers · pitch (− + R)  |  title strip (title, artist, Edit Grid, BPM and time, key ‹ ♫ ›) over the overview
    //   pad modes · eight pads (two rows) · OFF SYNC |◀ ▶ over the loop sizes  |  the platter
    // Deck 2 mirrors it, the platter next to the centre.
    const bool left = index % 2 == 0;
    auto outer = [left] (juce::Rectangle<int>& a, int w) { return left ? a.removeFromLeft (w) : a.removeFromRight (w); };
    auto inner = [left] (juce::Rectangle<int>& a, int w) { return left ? a.removeFromRight (w) : a.removeFromLeft (w); };

    const int pd = juce::jlimit (80, 250, juce::jmin (r.getHeight(), r.getWidth() / 4));
    auto plat = inner (r, pd);
    inner (r, 8);
    jog.setBounds (plat.withSizeKeepingCentre (pd, pd));
    {
        const auto j = jog.getBounds();
        slip.setBounds (j.getX(), j.getY(), 30, 14);
        gridBtn.setBounds (j.getRight() - 18, j.getY(), 18, 18);
        censorBtn.setBounds (j.getX(), j.getBottom() - 18, 20, 18);
        ejectBtn.setBounds (j.getRight() - 18, j.getBottom() - 18, 18, 18);
    }

    auto numCol = outer (r, 30);
    outer (r, 6);
    deckPick[0].setBounds (numCol.removeFromTop (22));
    numCol.removeFromTop (2);
    deckPick[1].setBounds (numCol.removeFromTop (18));
    numCol.removeFromTop (6);
    vinylBtn.setBounds (numCol.removeFromTop (14).expanded (6, 0).withX (numCol.getX() - (left ? 0 : 12)));
    numCol.removeFromTop (6);
    bendDown.setBounds (numCol.removeFromTop (16));
    numCol.removeFromTop (2);
    bendUp.setBounds (numCol.removeFromTop (16));
    numCol.removeFromTop (3);
    pitchBack.setBounds (numCol.removeFromBottom (16));
    numCol.removeFromBottom (3);
    pitch.setBounds (numCol.reduced (5, 0));

    auto strip = r.removeFromTop (juce::jlimit (44, 70, r.getHeight() * 38 / 100));
    r.removeFromTop (6);
    headerArea = strip;
    skinBlock = strip;
    overview.setBounds (strip.removeFromBottom (juce::jmax (12, strip.getHeight() * 32 / 100)).reduced (2, 1));
    auto keyBox = strip.removeFromRight (72).reduced (2);
    skinKey = keyBox.removeFromTop (keyBox.getHeight() / 2);
    keyDown.setBounds (keyBox.removeFromLeft (20));
    keyUp.setBounds (keyBox.removeFromRight (20));
    keySyncBtn.setBounds (keyBox.reduced (2, 0));
    strip.removeFromRight (4);
    skinBpm = strip.removeFromRight (72);
    editGridBtn.setBounds (strip.removeFromRight (64).removeFromBottom (16));
    skinTitle = strip.reduced (6, 2);

    auto icons = outer (r, 18);
    outer (r, 4);
    for (int k = 0; k < 4; ++k)
    {
        padModeBtns[(size_t) k].setBounds (icons.removeFromTop (18));
        icons.removeFromTop (3);
    }
    auto ctrl = inner (r, juce::jlimit (150, 230, r.getWidth() * 40 / 100));
    inner (r, 6);
    // Pads and controls are a short block under the title strip, like Serato (not stretched).
    const int ph = juce::jlimit (18, 44, (r.getHeight() - 3) / 2), pw = (r.getWidth() - 3 * 3) / 4;
    for (int p = 0; p < 8; ++p)
        pads[(size_t) p]->setBounds (r.getX() + (p % 4) * (pw + 3), r.getY() + (p / 4) * (ph + 3), pw, ph);
    ctrl = ctrl.withHeight (juce::jmin (ctrl.getHeight(), 24 + 6 + 2 * 22 + 3));

    auto top = ctrl.removeFromTop (juce::jmin (24, ctrl.getHeight() / 3));
    ctrl.removeFromTop (6);
    syncOffBtn.setBounds (top.removeFromLeft (30));
    top.removeFromLeft (2);
    const int tw = (top.getWidth() - 8) / 3;
    sync.setBounds (top.removeFromLeft (tw + 8));
    top.removeFromLeft (6);
    toStartBtn.setBounds (top.removeFromLeft (top.getWidth() / 3));
    top.removeFromLeft (2);
    play.setBounds (top);
    loopHalf.setBounds (ctrl.removeFromLeft (16));
    loopDouble.setBounds (ctrl.removeFromRight (16));
    ctrl.reduce (2, 0);
    const int lh = (ctrl.getHeight() - 3) / 2, lw = (ctrl.getWidth() - 3 * 3) / 4;
    for (int k = 0; k < 8; ++k)
        loopSizeBtns[(size_t) k].setBounds (ctrl.getX() + (k % 4) * (lw + 3), ctrl.getY() + (k / 4) * (lh + 3), lw, lh);

    std::vector<juce::Component*> list { &jog, &slip, &gridBtn, &censorBtn, &ejectBtn, &deckPick[0], &deckPick[1], &vinylBtn, &bendDown, &bendUp,
                                         &pitchBack, &pitch, &overview, &keyDown, &keyUp, &keySyncBtn, &editGridBtn, &syncOffBtn, &sync,
                                         &toStartBtn, &play, &loopHalf, &loopDouble };
    for (auto& b : padModeBtns) list.push_back (&b);
    for (auto& b : loopSizeBtns) list.push_back (&b);
    for (auto* c : list) c->setVisible (true);
    showOnly ({}, true);
    for (auto* c : list) c->setVisible (true);
    keySyncBtn.setIcon (Icon::music);
    keySyncBtn.setButtonText ({});
    localWaveform.setVisible (false);
    refreshSkin();
}

void DeckView::refreshSkin()
{
    if (skin == Skin::none) return;
    masterBtn.setToggleState (engine.masterDeck.load() == index, juce::dontSendNotification);
    activeBtn.setToggleState (deck.isLoopActive(), juce::dontSendNotification);
    auBtn.setToggleState (! rbManual, juce::dontSendNotification);
    maBtn.setToggleState (rbManual, juce::dontSendNotification);
    const int shownSizes = skin == Skin::traktor ? 3 : skin == Skin::serato ? 8 : 0;
    for (int k = 0; k < shownSizes; ++k)
    {
        const int i = juce::jlimit (0, (int) skinLoopSizes.size() - 1, loopFirst + k);
        const double size = skinLoopSizes[(size_t) i];
        auto& b = loopSizeBtns[(size_t) k];
        const auto text = loopSizeLabel (size);
        if (b.getButtonText() != text) b.setButtonText (text);
        b.setToggleState (deck.isLoopActive() && std::abs (deck.getLoopBeats() - size) < 1.0e-6, juce::dontSendNotification);
        b.setEnabled (deck.hasTrack());
    }
    const PadMode modes[4] = { PadMode::hotCue, PadMode::savedLoop, PadMode::roll, PadMode::sampler };
    for (int k = 0; k < 4; ++k) padModeBtns[(size_t) k].setToggleState (padMode == modes[k], juce::dontSendNotification);
    for (auto* b : { &cupBtn, &toStartBtn, &keySyncBtn, &keyDown, &keyUp, &editGridBtn, &activeBtn })
        b->setEnabled (deck.hasTrack());
    if (! skinPhase.isEmpty()) repaint (skinPhase);
    if (! skinKey.isEmpty()) repaint (skinKey);
}

void DeckView::paintSkin (juce::Graphics& g)
{
    const auto deckCol = Theme::get().deckColour (index);
    const auto track = deck.getTrack();
    const double pos = deck.getPosition(), len = deck.getLength();
    const double bpm = deck.getEffectiveBpm();
    const bool loading = engine.isLoading (index);
    juce::String title, artist, album;
    if (loading) title = engine.isAnalysingOnLoad (index) ? "Cargando y analizando…"_u : "Cargando…"_u;
    else if (track != nullptr)
    {
        title = track->meta.title.isNotEmpty() ? track->meta.title : track->file.getFileNameWithoutExtension();
        artist = track->meta.artist;
        album = track->file.getParentDirectory().getFileName();
    }
    auto cover = [&] (juce::Rectangle<int> a)
    {
        if (a.isEmpty()) return;
        g.setColour (colour (Col::bgRaised));
        g.fillRoundedRectangle (a.toFloat(), 3.0f);
        Icons::draw (g, Icon::music, a.toFloat().withSizeKeepingCentre (a.getWidth() * 0.45f, a.getHeight() * 0.45f), colour (Col::textTertiary));
    };
    const auto pct = deck.getPitch() * 100.0;
    const auto pctText = (pct >= 0 ? "+" : "") + juce::String (pct, 1) + "%";

    if (skin == Skin::traktor)
    {
        cover (skinArt);
        auto t = skinTitle.toFloat();
        Text::draw (g, track != nullptr || loading ? title : juce::String ("Vacío"_u), t.removeFromTop (t.getHeight() * 0.42f),
                    font (Type::deckTitle, Weight::semibold), colour (track != nullptr ? Col::textPrimary : Col::textDisabled));
        Text::draw (g, artist, t.removeFromTop (t.getHeight() / 2), font (Type::label), colour (Col::textSecondary));
        Text::draw (g, album, t, font (Type::label), colour (Col::textTertiary));
        if (track != nullptr)
        {
            auto tm = skinTime.toFloat();
            Text::drawTabular (g, "-" + formatTime (len - pos, false), tm.removeFromTop (tm.getHeight() * 0.42f), font (Type::title, Weight::medium),
                               colour (Col::textPrimary), juce::Justification::centredRight);
            Text::drawTabular (g, formatTime (pos, false), tm.removeFromTop (tm.getHeight() / 2), font (Type::label), colour (Col::textSecondary),
                               juce::Justification::centredRight);
            auto b = skinBpm.toFloat();
            Text::drawTabular (g, juce::String (bpm, 2), b.removeFromTop (b.getHeight() * 0.42f), font (Type::title, Weight::semibold),
                               colour (Col::textPrimary), juce::Justification::centredRight);
            Text::drawTabular (g, pctText, b.removeFromTop (b.getHeight() / 2), font (Type::label), colour (Col::textSecondary), juce::Justification::centredRight);
            if (track->grid().isValid())
                Text::drawTabular (g, juce::String (track->grid().bpm, 2), b, font (Type::label), colour (Col::textTertiary), juce::Justification::centredRight);
        }
        Text::draw (g, juce::String::charToString ((juce::juce_wchar) ('A' + index)), skinLetter.toFloat().removeFromTop (30.0f),
                    font (Type::display, Weight::bold), deckCol, juce::Justification::centredRight);
        // Phase meter: how far this deck's beat is from the other deck's (centre = in phase).
        if (! skinPhase.isEmpty())
        {
            const auto a = skinPhase.toFloat();
            g.setColour (colour (Col::bgField));
            g.fillRect (a);
            g.setColour (colour (Col::textTertiary));
            g.fillRect (a.getCentreX() - 0.5f, a.getY() - 2.0f, 1.0f, a.getHeight() + 4.0f);
            const auto& other = engine.deck (engine.otherDeck (index));
            const auto ot = other.getTrack();
            if (track != nullptr && ot != nullptr && track->grid().isValid() && ot->grid().isValid() && deck.isPlaying() && other.isPlaying())
            {
                double d = track->grid().beatAt (pos) - ot->grid().beatAt (other.getPosition());
                d -= std::floor (d + 0.5);
                const float w = (float) d * a.getWidth();
                g.setColour (deckCol);
                g.fillRect (w >= 0 ? a.withX (a.getCentreX()).withWidth (juce::jmax (2.0f, w)) : a.withX (a.getCentreX() + w).withWidth (-w));
            }
        }
        return;
    }

    if (skin == Skin::rekordbox)
    {
        Text::draw (g, juce::String (index + 1), skinNum.toFloat().removeFromTop (14.0f), font (Type::caption, Weight::bold), colour (Col::textPrimary));
        cover (skinArt);
        auto t = skinTitle.toFloat();
        Text::draw (g, track != nullptr || loading ? title : juce::String ("Not Loaded."), t.removeFromTop (t.getHeight() * 0.5f),
                    font (Type::deckTitle, Weight::bold), colour (track != nullptr ? Col::textPrimary : Col::textDisabled));
        if (track != nullptr)
        {
            auto line = t;
            auto timeArea = line.removeFromRight (juce::jmin (150.0f, line.getWidth() * 0.45f));
            Text::drawTabular (g, formatTime (pos), timeArea.removeFromRight (timeArea.getWidth() * 0.45f), font (Type::body), colour (Col::textTertiary),
                               juce::Justification::centredRight);
            Text::drawTabular (g, "-" + formatTime (len - pos), timeArea, font (Type::body, Weight::medium), colour (Col::textPrimary),
                               juce::Justification::centredRight);
            auto a = line.removeFromLeft (line.getWidth() * 0.55f);
            Text::draw (g, artist, a, font (Type::body), colour (Col::textSecondary));
            Text::drawTabular (g, bpm > 0 ? juce::String (bpm, 2) : juce::String ("--.--"), line, font (Type::body, Weight::medium), colour (Col::textPrimary));
        }
        const int shift = deck.getKeyShift();
        Text::drawTabular (g, shift == 0 ? juce::String ("±0"_u) : (shift > 0 ? "+" : "") + juce::String (shift), skinKey.toFloat(),
                           font (Type::label, Weight::bold), colour (shift == 0 ? Col::textPrimary : Col::cue), juce::Justification::centred);
        return;
    }

    // Serato: the title strip on black, BPM and time on the right, the key in its box.
    {
        g.setColour (juce::Colours::black);
        g.fillRect (skinBlock);
        auto t = skinTitle.toFloat();
        Text::draw (g, track != nullptr || loading ? title : juce::String ("Drag Song Here"), t.removeFromTop (t.getHeight() * 0.58f),
                    font (Type::deckTitle, Weight::medium), colour (track != nullptr ? Col::textPrimary : Col::textDisabled));
        Text::draw (g, artist, t, font (Type::label), colour (Col::textSecondary));
        if (track != nullptr)
        {
            auto b = skinBpm.toFloat().reduced (0.0f, 2.0f);
            Text::drawTabular (g, bpm > 0 ? juce::String (juce::roundToInt (bpm)) : juce::String ("--"), b.removeFromTop (b.getHeight() * 0.5f),
                               font (Type::body, Weight::semibold), colour (Col::textPrimary), juce::Justification::centredRight);
            Text::drawTabular (g, formatTime (len - pos), b, font (Type::body, Weight::semibold), colour (Col::textPrimary), juce::Justification::centredRight);
        }
        const auto k = skinKey.toFloat();
        g.setColour (colour (Col::bgRaised));
        g.fillRoundedRectangle (k, 2.0f);
        const auto keyText = deck.getEffectiveKey();
        Text::draw (g, keyText.isNotEmpty() ? keyText : juce::String ("—"_u), k, font (Type::body, Weight::semibold),
                    keyText.isNotEmpty() ? juce::Colour (0xffd36ae6) : colour (Col::textDisabled), juce::Justification::centred);
    }
}

//==============================================================================
void JogWheel::paintRekordbox (juce::Graphics& g)
{
    // rekordbox: a white ring with the red playhead mark, the blue inner circle, the BPM in the middle and
    // the pitch and its range under it.
    auto b = getLocalBounds().toFloat();
    const float d = juce::jmin (b.getWidth(), b.getHeight()) - 2.0f;
    auto disc = juce::Rectangle<float> (d, d).withCentre (b.getCentre());
    const bool has = deck.hasTrack();
    g.setColour (juce::Colour (0xff141414));
    g.fillEllipse (disc);
    const float ringW = juce::jmax (2.5f, d * 0.03f);
    g.setColour (juce::Colours::white.withAlpha (has ? 0.95f : 0.35f));
    g.drawEllipse (disc.reduced (ringW * 0.5f + 1.0f), ringW);
    if (has)
    {
        const float a = (float) std::fmod (deck.getPosition() * (33.333 / 60.0), 1.0) * juce::MathConstants<float>::twoPi;
        const auto c = disc.getCentre();
        const float rr = disc.getWidth() * 0.5f - ringW - 1.0f;
        const float s = juce::jmax (5.0f, d * 0.05f);
        juce::Path mark;
        mark.addRectangle (-s * 0.5f, -s * 0.5f, s, s);
        g.setColour (juce::Colour (0xffe0303a));
        g.fillPath (mark, juce::AffineTransform::rotation (juce::MathConstants<float>::pi * 0.25f + a).translated (c.x + std::sin (a) * rr, c.y - std::cos (a) * rr));
    }
    auto innerC = disc.reduced (d * 0.11f);
    g.setColour (juce::Colour (0xff2f6fe0));
    g.drawEllipse (innerC, juce::jmax (2.0f, d * 0.022f));
    if (! has) return;
    const double bpm = deck.getEffectiveBpm();
    auto text = innerC.reduced (innerC.getWidth() * 0.12f);
    auto top = text.removeFromTop (text.getHeight() * 0.58f);
    const auto whole = bpm > 0 ? juce::String ((int) std::floor (bpm)) : juce::String ("--");
    const auto frac = bpm > 0 ? "." + juce::String (juce::roundToInt ((bpm - std::floor (bpm)) * 100.0)).paddedLeft ('0', 2) : juce::String();
    const auto bigF = font (d > 150.0f ? Type::display : Type::title, Weight::semibold);
    const auto smallF = font (Type::label, Weight::semibold);
    const float w1 = juce::GlyphArrangement::getStringWidth (bigF, whole), w2 = juce::GlyphArrangement::getStringWidth (smallF, frac);
    auto line = top.withSizeKeepingCentre (w1 + w2 + 2.0f, top.getHeight());
    Text::drawTabular (g, whole, line.removeFromLeft (w1 + 1.0f), bigF, juce::Colours::white, juce::Justification::bottomRight);
    Text::drawTabular (g, frac, line, smallF, juce::Colours::white, juce::Justification::bottomLeft);
    const auto pct = deck.getPitch() * 100.0;
    auto low = text.removeFromTop (text.getHeight() * 0.5f);
    const auto range = "±"_u + juce::String (juce::roundToInt (deck.getPitchRange() * 100.0));
    auto l = low.withSizeKeepingCentre (juce::jmin (low.getWidth(), 90.0f), low.getHeight());
    Text::drawTabular (g, juce::String (pct, 1) + "%", l.removeFromLeft (l.getWidth() * 0.55f), font (Type::caption, Weight::medium),
                       juce::Colours::white.withAlpha (0.85f), juce::Justification::centredRight);
    Text::drawTabular (g, " " + range, l, font (Type::caption, Weight::medium), juce::Colour (0xffe0303a), juce::Justification::centredLeft);
}

void JogWheel::paintSerato (juce::Graphics& g)
{
    // Serato: a white platter with the red mark turning, the BPM in blue, the pitch and range, elapsed and remaining.
    auto b = getLocalBounds().toFloat();
    const float d = juce::jmin (b.getWidth(), b.getHeight()) - 2.0f;
    auto disc = juce::Rectangle<float> (d, d).withCentre (b.getCentre());
    const bool has = deck.hasTrack();
    g.setColour (juce::Colour (has ? 0xfff4f4f4 : 0xff5a5a5a));
    g.fillEllipse (disc);
    g.setColour (juce::Colour (0xff3a3a3a));
    g.drawEllipse (disc.reduced (0.5f), 1.0f);
    const auto c = disc.getCentre();
    if (has)
    {
        const float a = (float) std::fmod (deck.getPosition() * (33.333 / 60.0), 1.0) * juce::MathConstants<float>::twoPi;
        const float rOut = d * 0.5f - 2.0f, w = juce::jmax (4.0f, d * 0.07f);
        juce::Path needle;
        needle.addRoundedRectangle (-w * 0.5f, -rOut, w, rOut * 0.9f, w * 0.3f);
        g.setColour (juce::Colour (0xffc8262b).withAlpha (0.9f));
        g.fillPath (needle, juce::AffineTransform::rotation (a).translated (c.x, c.y));
    }
    g.setColour (juce::Colour (0xffa0a0a0));
    g.fillEllipse (juce::Rectangle<float> (d * 0.14f, d * 0.14f).withCentre (c));
    if (! has) return;
    const auto dark = juce::Colour (0xff111111);
    const double bpm = deck.getEffectiveBpm();
    auto area = disc.reduced (d * 0.16f);
    auto top = area.removeFromTop (area.getHeight() * 0.32f);
    Text::drawTabular (g, bpm > 0 ? juce::String (bpm, 1) : juce::String ("--"), top, font (d > 150.0f ? Type::display : Type::title, Weight::semibold),
                       juce::Colour (0xff2f7fd8), juce::Justification::centredBottom);
    auto mid = area.removeFromTop (area.getHeight() * 0.3f);
    const auto pct = deck.getPitch() * 100.0;
    Text::drawTabular (g, (pct >= 0 ? "+" : "") + juce::String (pct, 1) + "%", mid.removeFromLeft (mid.getWidth() * 0.4f), font (Type::caption, Weight::semibold),
                       dark, juce::Justification::centredLeft);
    Text::drawTabular (g, "±"_u + juce::String (juce::roundToInt (deck.getPitchRange() * 100.0)), mid.removeFromRight (mid.getWidth() * 0.5f),
                       font (Type::caption, Weight::semibold), dark, juce::Justification::centredRight);
    const double pos = deck.getPosition(), len = deck.getLength();
    const auto timeF = font (d > 150.0f ? Type::body : Type::caption, Weight::semibold);
    Text::drawTabular (g, formatTime (pos), area.removeFromTop (area.getHeight() * 0.5f), timeF, dark, juce::Justification::centred);
    Text::drawTabular (g, formatTime (len - pos), area, timeF, dark, juce::Justification::centredTop);
}

} // namespace om
