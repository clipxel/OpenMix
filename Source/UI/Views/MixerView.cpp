#include "MixerView.h"
#include "../ControlLayout.h"
#include <BinaryData.h>

namespace om
{

static juce::String dbText (double db)
{
    if (db <= -99.0) return "KILL";
    return (db > 0.05 ? "+" : "") + juce::String (db, 1) + " dB";
}

MixerView::Strip::Strip (int i) : index (i) {}

//==============================================================================
int XPad::segments() const
{
    const auto t = (BeatFx::Type) engine.beatFx().type.load();
    return juce::jmin (juce::jlimit (4, 8, getWidth() / 20), BeatFx::beatSteps (t));
}

int XPad::indexAt (int seg) const
{
    // The X-PAD's positions: consecutive BEAT values around the effect's usual one.
    const auto t = (BeatFx::Type) engine.beatFx().type.load();
    const int n = BeatFx::beatSteps (t), k = segments();
    int def = 0;
    for (int i = 0; i < n; ++i)
        if (std::abs (BeatFx::paramAt (t, i) - BeatFx::defaultParam (t)) < 1.0e-6f) def = i;
    const int first = juce::jlimit (0, juce::jmax (0, n - k), def - k / 2);
    return juce::jmin (n - 1, first + seg);
}

int XPad::segmentAt (int x) const
{
    return juce::jlimit (0, segments() - 1, x * segments() / juce::jmax (1, getWidth()));
}

void XPad::touch (int x)
{
    auto& b = engine.beatFx();
    const int seg = segmentAt (x);
    if (seg == held) return;
    held = seg;
    b.timeMs = 0.0f;
    b.param = BeatFx::paramAt ((BeatFx::Type) b.type.load(), indexAt (seg));
    b.on = true;
    repaint();
}

void XPad::mouseDown (const juce::MouseEvent& e)
{
    auto& b = engine.beatFx();
    savedParam = b.param.load();
    savedTime = b.timeMs.load();
    savedOn = b.on.load();
    held = -1;
    touch (e.x);
}

void XPad::mouseDrag (const juce::MouseEvent& e)     { touch (e.x); }

void XPad::mouseUp (const juce::MouseEvent&)
{
    auto& b = engine.beatFx();
    b.param = savedParam;
    b.timeMs = savedTime;
    b.on = savedOn;
    held = -1;
    repaint();
}

void XPad::paint (juce::Graphics& g)
{
    const auto t = (BeatFx::Type) engine.beatFx().type.load();
    const int k = segments();
    auto r = getLocalBounds().toFloat();
    g.setColour (colour (Col::bgField));
    g.fillRoundedRectangle (r, 4.0f);
    const float w = r.getWidth() / (float) k;
    for (int i = 0; i < k; ++i)
    {
        auto cell = juce::Rectangle<float> (r.getX() + w * (float) i, r.getY(), w, r.getHeight()).reduced (1.0f);
        if (i == held)
        {
            g.setColour (colour (Col::clip).withAlpha (0.85f));
            g.fillRoundedRectangle (cell, 3.0f);
        }
        Text::draw (g, BeatFx::paramText (t, BeatFx::paramAt (t, indexAt (i))), cell, font (Type::micro, Weight::bold),
                    i == held ? juce::Colours::white : colour (Col::textSecondary), juce::Justification::centred, false);
    }
    g.setColour (colour (Col::line));
    g.drawRoundedRectangle (r.reduced (0.5f), 4.0f, 1.0f);
}

MixerView::MixerView (AudioEngine& e) : engine (e)
{
    for (int i = 0; i < AudioEngine::numDecks; ++i)
    {
        strips[(size_t) i] = std::make_unique<Strip> (i);
        bindStrip (*strips[(size_t) i]);
    }

    masterKnob.setRange (-40.0, 6.0);
    masterKnob.setSkewFactorFromMidPoint (-6.0);
    masterKnob.setDefault (0.0);
    masterKnob.formatter = [] (double v) { return v <= -39.9 ? juce::String ("MUTE") : dbText (v); };
    masterKnob.bind ({ [this] { return (double) engine.masterDb.load(); }, [this] (double v) { engine.masterDb = (float) v; } });
    masterMeter.setSource (&engine.masterMeter());

    cueMix.setRange (0.0, 1.0);
    cueMix.setDefault (0.5);
    cueMix.formatter = [] (double v) { return v < 0.02 ? juce::String ("CUE") : v > 0.98 ? juce::String ("MASTER")
                                                                              : juce::String ((int) std::round (v * 100)) + "% MST"; };
    cueMix.setTooltip ("MIXING: CUE ↔ MASTER en los auriculares"_u);
    cueMix.bind ({ [this] { return (double) engine.cueMix.load(); }, [this] (double v) { engine.cueMix = (float) v; } });

    phones.setRange (-40.0, 6.0);
    phones.setSkewFactorFromMidPoint (-6.0);
    phones.setDefault (0.0);
    phones.formatter = [] (double v) { return dbText (v); };
    phones.setTooltip ("Volumen de los auriculares"_u);
    phones.bind ({ [this] { return (double) engine.phonesDb.load(); }, [this] (double v) { engine.phonesDb = (float) v; } });

    crossfader.setRange (-1.0, 1.0);
    crossfader.setDefault (0.0);
    crossfader.setTicks (11);
    crossfader.bind ({ [this] { return (double) engine.crossfaderHandle(); }, [this] (double v) { engine.moveCrossfader ((float) v); } });
    crossfader.setTooltip ("Crossfader (doble clic: centro)");

    curve.setCompact (true);
    curve.onChange = [this] (int c) { engine.crossfaderCurve = c; };

    limBtn.setTextType (Type::micro, Weight::bold);
    limBtn.setLitColour (colour (Col::play));
    limBtn.setTooltip ("Limitador master true-peak (look-ahead). Techo en Configuración › Interfaz");
    limBtn.onClick = [this] { engine.limiter().enabled = ! engine.limiter().enabled.load(); };

    eqModeBtn.setTextType (Type::micro, Weight::bold);
    eqModeBtn.setFitCaption (true);
    eqModeBtn.setLitColour (accent());
    eqModeBtn.setTooltip ("EQ de stems. Encendido: las perillas de EQ mueven los stems. Graves: beat (bombo y bajo). "
                          "Medios: a la izquierda saca la voz, a la derecha la melodía. Agudos: hi-hats. Apagado: EQ de frecuencias."_u);
    eqModeBtn.onClick = [this] { engine.setStemEq (! engine.stemEq.load()); if (onStemEqChanged) onStemEqChanged(); };
    addAndMakeVisible (eqModeBtn);

    // SOUND COLOR FX: one button lit for the whole mixer; each channel's COLOR knob applies it.
    using C = ChannelStrip::Color;
    const C order[] = { C::space, C::dubEcho, C::sweep, C::noise, C::crush, C::filter };
    for (size_t k = 0; k < colorBtns.size(); ++k)
    {
        const int c = (int) order[k];
        auto b = std::make_unique<Button> (ChannelStrip::colorName (order[k]));
        b->setTextType (Type::micro, Weight::bold);
        b->setTooltip (juce::String::fromUTF8 ("SOUND COLOR FX: encendelo y girá la perilla COLOR de cada canal. Otra vez: se apaga"));
        b->onClick = [this, c] { selectColor (colorSelected == c ? -1 : c); };
        addAndMakeVisible (*b);
        colorBtns[k] = std::move (b);
    }
    colorParam.setRange (0.0, 1.0);
    colorParam.setDefault (0.5);
    colorParam.formatter = [] (double v) { return juce::String ((int) std::round (v * 100)) + "%"; };
    colorParam.setTooltip ("PARAMETER: ajusta el SOUND COLOR FX encendido"_u);
    colorParam.bind ({ [this] { return (double) engine.channel (0).colorParam.load(); },
                       [this] (double v) { for (int d = 0; d < AudioEngine::numDecks; ++d) engine.channel (d).colorParam = (float) v; } });
    colorSelected = engine.channel (0).colorOn.load() ? engine.channel (0).colorType.load() : -1;

    // BEAT FX
    auto& bx = engine.beatFx();
    beatDown.setTooltip ("BEAT ◀: menos beats"_u);
    beatUp.setTooltip ("BEAT ▶: más beats"_u);
    beatDown.onClick = [this] { engine.beatFx().stepBeat (-1); };
    beatUp.onClick   = [this] { engine.beatFx().stepBeat (+1); };
    fxSelect.setTextType (Type::caption, Weight::bold);
    fxSelect.setTooltip ("BEAT FX SELECT: elegir el efecto"_u);
    fxSelect.onClick = [this] { showFxMenu(); };
    chSelect.setTextType (Type::caption, Weight::bold);
    chSelect.setTooltip ("FX CH SELECT: dónde se aplica el efecto (canal 1, canal 2, lado A o B del crossfader, o el master)"_u);
    chSelect.onClick = [this] { showTargetMenu(); };
    const char* bandNames[] = { "LOW", "MID", "HI" };
    for (int k = 0; k < 3; ++k)
    {
        auto b = std::make_unique<Button> (bandNames[k]);
        b->setTextType (Type::micro, Weight::bold);
        b->setTooltip ("FX FREQUENCY: la banda pasa por el efecto (apagada: queda sin efecto)"_u);
        b->onClick = [this, k] { auto& f = engine.beatFx().bands[(size_t) k]; f = ! f.load(); };
        addAndMakeVisible (*b);
        bandBtns[(size_t) k] = std::move (b);
    }
    fxLevel.setRange (0.0, 1.0);
    fxLevel.setDefault (0.5);
    fxLevel.formatter = [] (double v) { return juce::String ((int) std::round (v * 100)) + "%"; };
    fxLevel.bind ({ [&bx] { return (double) bx.level.load(); }, [&bx] (double v) { bx.level = (float) v; } });
    // TIME: milliseconds instead of the BEAT fraction (REVERB: its amount). Fully left = follow BEAT.
    fxTime.setRange (0.0, 1.0);
    fxTime.setDefault (0.0);
    fxTime.formatter = [this] (double v)
    {
        if ((BeatFx::Type) engine.beatFx().type.load() == BeatFx::Type::reverb) return BeatFx::paramText (BeatFx::Type::reverb, (float) v);
        return v < 0.02 ? juce::String ("BEAT") : juce::String (juce::roundToInt (10.0 * std::pow (1600.0, v))) + " ms";
    };
    fxTime.setTooltip ("TIME: tiempo del efecto en milisegundos (todo a la izquierda: sigue el BEAT; los botones BEAT vuelven al tempo)"_u);
    fxTime.bind ({ [this]
                   {
                       auto& b = engine.beatFx();
                       if ((BeatFx::Type) b.type.load() == BeatFx::Type::reverb) return (double) b.param.load();
                       const float ms = b.timeMs.load();
                       return ms <= 0.0f ? 0.0 : std::log ((double) ms / 10.0) / std::log (1600.0);
                   },
                   [this] (double v)
                   {
                       auto& b = engine.beatFx();
                       if ((BeatFx::Type) b.type.load() == BeatFx::Type::reverb) { b.param = (float) v; return; }
                       b.timeMs = v < 0.02 ? 0.0f : (float) (10.0 * std::pow (1600.0, v));
                   } });
    tapBtn.setTextType (Type::micro, Weight::bold);
    tapBtn.setTooltip ("TAP: tocá al ritmo para marcar el BPM del efecto"_u);
    tapBtn.onClick = [this] { engine.beatFx().tap(); };
    autoBtn.setTextType (Type::micro, Weight::bold);
    autoBtn.setTooltip ("AUTO: el efecto sigue el tempo del tema"_u);
    autoBtn.onClick = [this] { engine.beatFx().tapBpm = 0.0f; };
    xpad.setTooltip ("X-PAD: mantené una posición y el efecto suena con ese BEAT; al soltar vuelve como estaba"_u);

    fxOn.setTextType (Type::label, Weight::bold);
    fxOn.setLitColour (colour (Col::clip));
    fxOn.setTooltip ("BEAT FX ON/OFF"_u);
    fxOn.onClick = [this] { auto& b = engine.beatFx(); b.on = ! b.on.load(); };

    for (auto* c : std::initializer_list<juce::Component*> { &masterKnob, &masterMeter, &cueMix, &phones, &crossfader, &curve, &limBtn,
                                                             &colorParam, &beatDown, &beatUp, &fxSelect, &chSelect, &fxLevel, &fxOn,
                                                             &fxTime, &tapBtn, &autoBtn, &xpad })
        addAndMakeVisible (c);
}

void MixerView::setVdjVisibility (bool vdj)
{
    // AUDIO shows the channels; with VIDEO on, the Video tab shows them too, around the master picture.
    const bool stripsTab = vdjTab == 0 || (vdjTab == 1 && centreView != nullptr);
    if (! vdjInit)
    {
        vdjInit = true;
        for (int t = 0; t < 4; ++t)
        {
            vdjTabs[(size_t) t].setTextType (Type::micro, Weight::bold);
            vdjTabs[(size_t) t].onClick = [this, t] { vdjTab = t; resized(); repaint(); };
            addChildComponent (vdjTabs[(size_t) t]);
        }
        for (int s2 = 0; s2 < 2; ++s2)
        {
            auto& e = eqMenuBtn[(size_t) s2];
            e.setIcon (Icon::chevronDown);
            e.setTooltip ("Ecualizador: frecuencias (HIGH · MID · LOW) o stems (HIHAT · MEL/VOZ · KICK)"_u);
            e.onClick = [this, s2] { showEqMenu (s2); };
            addChildComponent (e);
            auto& c = colorMenuBtn[(size_t) s2];
            c.setIcon (Icon::chevronDown);
            c.setTooltip ("Elegir el efecto de la perilla de filtro de este canal"_u);
            c.onClick = [this, s2] { showColorMenu (s2); };
            addChildComponent (c);
        }
        videoTabBtn.setTextType (Type::caption, Weight::bold);
        videoTabBtn.onClick = [this] { if (onToggleVideo) onToggleVideo(); };
        addChildComponent (videoTabBtn);
    }
    vdjShown = vdj;
    for (auto& t : vdjTabs) t.setVisible (vdj);
    for (int s2 = 0; s2 < 2; ++s2)
    {
        eqMenuBtn[(size_t) s2].setVisible (vdj && stripsTab);
        colorMenuBtn[(size_t) s2].setVisible (vdj && stripsTab);
    }
    videoTabBtn.setVisible (vdj && vdjTab == 1 && centreView == nullptr);
    for (int t = 0; t < 4; ++t) vdjTabs[(size_t) t].setToggleState (t == vdjTab, juce::dontSendNotification);

    // The OpenMix mixer's own parts: hidden in VirtualDJ's (they live in its tabs).
    const bool master = ! vdj || vdjTab == 3, scratch = ! vdj || vdjTab == 2;
    for (auto* c : std::initializer_list<juce::Component*> { &masterKnob, &limBtn, &masterMeter, &cueMix, &phones })
        c->setVisible (master);
    curve.setVisible (scratch);
    for (auto& b : colorBtns) b->setVisible (! vdj);
    colorParam.setVisible (! vdj);
    if (vdj) eqModeBtn.setVisible (false);
    crossfader.setVisible (true);
    for (auto& sp : strips)
    {
        const bool on = engine.isVisible (sp->index);
        for (auto* c : std::initializer_list<juce::Component*> { &sp->trim, &sp->hi, &sp->mid, &sp->low, &sp->color, &sp->cue, &sp->fader, &sp->meter })
            c->setVisible (on && (! vdj || stripsTab));
        sp->assign.setVisible (on && scratch);
    }
    if (! vdj)
        for (auto& sp : strips)
        {
            sp->trim.setLabel ({}); sp->hi.setLabel ({}); sp->mid.setLabel ({}); sp->low.setLabel ({});
            sp->color.setLabel ("COLOR");
        }
    vdjLabelKey.clear();
}

void MixerView::updateVdjLabels()
{
    const bool stems = engine.stemEq.load();
    juce::String key (stems ? "s" : "f");
    for (auto& sp : strips) key << sp->index << ":" << engine.channel (sp->index).colorType.load() << (int) engine.channel (sp->index).colorOn.load();
    if (key == vdjLabelKey) return;
    vdjLabelKey = key;
    for (auto& sp : strips)
    {
        sp->trim.setLabel ("GAIN");
        sp->hi.setLabel (stems ? "HIHAT" : "HIGH");
        sp->mid.setLabel (stems ? "MEL/VOZ" : "MID");
        sp->low.setLabel (stems ? "KICK" : "LOW");
        const auto& ch = engine.channel (sp->index);
        const auto c = (ChannelStrip::Color) ch.colorType.load();
        sp->color.setLabel (! ch.colorOn.load() || c == ChannelStrip::Color::filter ? juce::String ("FILTRO") : ChannelStrip::colorName (c));
    }
}

void MixerView::showEqMenu (int s2)
{
    juce::PopupMenu m;
    const bool stems = engine.stemEq.load();
    auto set = [this] (bool on) { if (engine.stemEq.load() != on) { engine.setStemEq (on); if (onStemEqChanged) onStemEqChanged(); } };
    m.addItem ("Frecuencias (HIGH · MID · LOW)"_u, true, ! stems, [set] { set (false); });
    m.addItem ("Stems (HIHAT · MEL/VOZ · KICK)"_u, true, stems, [set] { set (true); });
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&eqMenuBtn[(size_t) s2]));
}

void MixerView::showColorMenu (int s2)
{
    auto& ch = engine.channel (side (s2).index);
    juce::PopupMenu m;
    using C = ChannelStrip::Color;
    for (auto c : { C::filter, C::space, C::dubEcho, C::sweep, C::noise, C::crush })
        m.addItem (c == C::filter ? juce::String ("FILTRO") : ChannelStrip::colorName (c), true,
                   ch.colorOn.load() && ch.colorType.load() == (int) c, [&ch, c] { ch.colorType = (int) c; ch.colorOn = true; });
    m.addSeparator();
    m.addItem ("Ajustar parámetro…"_u, [this, s2, &ch]
    {
        // The effect's PARAMETER for this channel, in a small dial under the arrow.
        struct ParamBox : juce::Component
        {
            explicit ParamBox (ChannelStrip& c) : chan (c)
            {
                knob.setRange (0.0, 1.0);
                knob.setDefault (0.5);
                knob.setAlwaysShowValue (true);
                knob.formatter = [] (double v) { return juce::String ((int) std::round (v * 100)) + "%"; };
                knob.bind ({ [this] { return (double) chan.colorParam.load(); }, [this] (double v) { chan.colorParam = (float) v; } });
                knob.syncFromEngine();
                addAndMakeVisible (knob);
                setSize (96, 96);
            }
            void resized() override { knob.setBounds (getLocalBounds().reduced (6)); }
            ChannelStrip& chan;
            Knob knob { "PARAMETER", false };
        };
        juce::CallOutBox::launchAsynchronously (std::make_unique<ParamBox> (ch), colorMenuBtn[(size_t) s2].getScreenBounds(), nullptr);
    });
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&colorMenuBtn[(size_t) s2]));
}

void MixerView::layoutVirtualDj()
{
    auto r = getLocalBounds().reduced (6, 4);
    vdjTabRow = r.removeFromTop (20);
    {
        auto t = vdjTabRow;
        const int w = t.getWidth() / 4;
        for (int i = 0; i < 4; ++i) vdjTabs[(size_t) i].setBounds (i == 3 ? t : t.removeFromLeft (w));
    }
    r.removeFromTop (8);
    // The crossfader in its box at the bottom.
    auto xfRow = r.removeFromBottom (34);
    r.removeFromBottom (8);
    // VIDEO: narrower EQ columns and smaller knobs, so the master picture in the centre gets the room.
    const bool vid = centreView != nullptr && vdjTab == 1;
    const int outerW = r.getWidth() * (vid ? 20 : 27) / 100, innerW = r.getWidth() * (vid ? 17 : 21) / 100;
    vdjCentre = r.withTrimmedLeft (outerW).withTrimmedRight (outerW);
    // As wide as the centre panel, under it.
    vdjXfBox = xfRow.withX (vdjCentre.getX()).withWidth (vdjCentre.getWidth());
    crossfader.setBounds (vdjXfBox.reduced (10, 5));
    // VIDEO: the master picture (with AUDIO · LINK · VIDEO and SALIDA) across the top of the centre;
    // the EQ columns keep their full height, gain and faders start under it.
    int monitorH = 0;
    if (centreView != nullptr)
        centreView->setVisible (vdjTab == 1);        // the picture lives in the Video tab
    if (vdjTab == 1 && vid)
    {
        // Compact (Mariano's sketch, 5/12/2026): a thin column per channel on the outside, top to bottom
        // GAIN, HIGH, MID, LOW, FILTRO, then the volume fader with its meter on the outer side and the
        // headphone cue; the master picture takes everything in between.
        const int colW = juce::jlimit (42, 60, r.getWidth() * 6 / 100);
        for (int i = 0; i < 2; ++i)
        {
            auto& s2 = side (i);
            auto col = i == 0 ? r.removeFromLeft (colW) : r.removeFromRight (colW);
            (i == 0 ? r.removeFromLeft (6) : r.removeFromRight (6));
            const int kh = juce::jlimit (20, 30, col.getWidth() - 8);
            const int rowH = juce::jmin ((col.getHeight() * 55 / 100) / 5, kh + 16);
            for (auto* k : { &s2.trim, &s2.hi, &s2.mid, &s2.low, &s2.color })
            {
                k->setLabelPosition (Knob::LabelPosition::below);
                k->setBounds (col.removeFromTop (rowH).withSizeKeepingCentre (col.getWidth(), juce::jmin (rowH, kh + 12)));
            }
            auto arrowAt = [i] (const Knob& k) { return juce::Rectangle<int> (i == 0 ? k.getRight() - 9 : k.getX(), k.getY(), 9, 9); };
            eqMenuBtn[(size_t) i].setBounds (arrowAt (s2.hi));
            colorMenuBtn[(size_t) i].setBounds (arrowAt (s2.color));

            col.removeFromTop (6);
            auto cueRow = col.removeFromBottom (18);
            s2.cue.setBounds (cueRow.withSizeKeepingCentre (juce::jmin (30, cueRow.getWidth()), 16));
            col.removeFromBottom (4);
            auto fz = col.withSizeKeepingCentre (juce::jmin (col.getWidth(), 22 + 9), col.getHeight());
            auto meterCol = i == 0 ? fz.removeFromLeft (6) : fz.removeFromRight (6);    // meter on the outside
            s2.meter.setBounds (meterCol.reduced (0, 2));
            (i == 0 ? fz.removeFromLeft (3) : fz.removeFromRight (3));
            s2.fader.setBounds (fz);
        }
        // The master picture fills the middle, down to the crossfader.
        centreView->setBounds (r);
        vdjCentre = r;
        vdjXfBox = xfRow.withX (r.getX()).withWidth (r.getWidth());
        crossfader.setBounds (vdjXfBox.reduced (10, 5));
    }
    else if (vdjTab == 0)
    {
        for (int i = 0; i < 2; ++i)
        {
            auto& s2 = side (i);
            auto outer = i == 0 ? r.removeFromLeft (outerW) : r.removeFromRight (outerW);
            const int kh = vid ? juce::jlimit (26, 38, outer.getHeight() / 5) : juce::jlimit (30, 52, outer.getHeight() / 4);
            const int rowH = outer.getHeight() / 4;
            for (auto* k : { &s2.hi, &s2.mid, &s2.low, &s2.color })
            {
                k->setLabelPosition (Knob::LabelPosition::below);
                // Same width for all four, centred in the column; the ▾ arrows sit in the side margin.
                k->setBounds (outer.removeFromTop (rowH).withSizeKeepingCentre (outer.getWidth(), kh).reduced (12, 0));
            }
            // ▾ beside the first EQ knob and beside the filter, on the inner side.
            auto arrowAt = [i] (const Knob& k) { return juce::Rectangle<int> (i == 0 ? k.getRight() : k.getX() - 12, k.getY() + 2, 12, 12); };
            eqMenuBtn[(size_t) i].setBounds (arrowAt (s2.hi));
            colorMenuBtn[(size_t) i].setBounds (arrowAt (s2.color));

            auto inner = i == 0 ? r.removeFromLeft (innerW) : r.removeFromRight (innerW);
            if (monitorH > 0) inner.removeFromTop (monitorH + 6);
            inner.reduce (2, 4);
            s2.trim.setLabelPosition (Knob::LabelPosition::below);
            s2.trim.setBounds (inner.removeFromTop (kh));
            inner.removeFromTop (4);
            auto cueRow = inner.removeFromBottom (24);
            s2.cue.setBounds (cueRow.withSizeKeepingCentre (juce::jmin (40, cueRow.getWidth()), 22));
            inner.removeFromBottom (6);
            s2.fader.setBounds (inner.withSizeKeepingCentre (Size::faderWidth, inner.getHeight()));
        }
        // The two channel meters side by side in the middle.
        auto mid = r.withSizeKeepingCentre (juce::jmin (r.getWidth(), 22), r.getHeight());
        const auto& f = side (0).fader.getBounds();
        mid = mid.withY (f.getY()).withHeight (f.getHeight());
        side (0).meter.setBounds (mid.removeFromLeft (mid.getWidth() / 2 - 1).reduced (1, 2));
        side (1).meter.setBounds (mid.withTrimmedLeft (2).reduced (1, 2));
    }
    else if (vdjTab == 1)
    {
        videoTabBtn.setBounds (vdjCentre.withSizeKeepingCentre (juce::jmin (160, getWidth() - 20), 32).withY (r.getY() + monitorH + 20));
    }
    else if (vdjTab == 2)
    {
        // Scratch: where each channel goes on the crossfader, and the crossfader curve.
        auto a = r.reduced (4, 10);
        auto rowA = a.removeFromTop (24);
        side (0).assign.setBounds (rowA.removeFromLeft (rowA.getWidth() / 2 - 4));
        side (1).assign.setBounds (rowA.withTrimmedLeft (8));
        a.removeFromTop (16);
        curve.setBounds (a.removeFromTop (24));
    }
    else
    {
        // MAESTRO: two framed groups, one under the other, and the master meter at full height on the right.
        //   SALIDA       MASTER knob · LIM with how much it is reducing
        //   AURICULARES  LEVEL · MIXING
        auto a = r.reduced (6, 2);
        auto meterCol = a.removeFromRight (18);
        masterMeter.setBounds (meterCol.reduced (2, 0));
        a.removeFromRight (8);
        const int hdr = 16, gap = 10;
        const int groupH = juce::jmin (130, (a.getHeight() - gap) / 2);
        const int kh = juce::jlimit (36, 64, groupH - hdr - 12);
        for (int k = 0; k < 2; ++k)
        {
            maestroBox[k] = a.removeFromTop (groupH);
            a.removeFromTop (gap);
            auto body = maestroBox[k].reduced (6, 4).withTrimmedTop (hdr);
            auto left = body.removeFromLeft (body.getWidth() / 2);
            if (k == 0)
            {
                masterKnob.setLabelPosition (Knob::LabelPosition::below);
                masterKnob.setBounds (left.withSizeKeepingCentre (left.getWidth(), juce::jmin (left.getHeight(), kh)));
                auto lim = body.withSizeKeepingCentre (juce::jmin (56, body.getWidth()), juce::jmin (body.getHeight(), 42));
                limBtn.setBounds (lim.removeFromTop (22));
                maestroGr = lim.withTrimmedTop (4);
            }
            else
            {
                for (auto* kn : { &phones, &cueMix }) kn->setLabelPosition (Knob::LabelPosition::below);
                phones.setBounds (left.withSizeKeepingCentre (left.getWidth(), juce::jmin (left.getHeight(), kh)));
                cueMix.setBounds (body.withSizeKeepingCentre (body.getWidth(), juce::jmin (body.getHeight(), kh)));
            }
        }
        grArea = {};
        clipLabelArea = {};
    }
    masterArea = colorArea = fxArea = logoArea = phonesArea = {};
}

void MixerView::setShowBeatFx (bool s)
{
    wantBeatFx = s;
    resized();
    repaint();
}

void MixerView::applyBeatFxVisibility (bool s)
{
    showBeatFx = s;
    for (auto* c : std::initializer_list<juce::Component*> { &beatDown, &beatUp, &fxSelect, &chSelect, &fxLevel, &fxOn, &fxTime, &tapBtn, &autoBtn, &xpad })
        c->setVisible (s);
    for (auto& b : bandBtns) b->setVisible (s);
}

void MixerView::selectColor (int c)
{
    colorSelected = c;
    for (int d = 0; d < AudioEngine::numDecks; ++d)
    {
        auto& ch = engine.channel (d);
        if (c >= 0) ch.colorType = c;
        ch.colorOn = c >= 0;
    }
}

void MixerView::showFxMenu()
{
    auto& bx = engine.beatFx();
    juce::PopupMenu m;
    m.addSectionHeader ("BEAT FX");
    for (auto t : BeatFx::clubOrder())
        m.addItem (BeatFx::typeName (t), true, bx.type.load() == (int) t, [&bx, t] { bx.select (t); });
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&fxSelect));
}

void MixerView::showTargetMenu()
{
    auto& bx = engine.beatFx();
    juce::PopupMenu m;
    m.addSectionHeader ("FX CH SELECT");
    for (int t = 0; t < AudioEngine::BeatFxSection::numTargets; ++t)
        m.addItem ((t <= 1 ? juce::String ("CANAL ") : juce::String()) + AudioEngine::BeatFxSection::targetName (t), true, bx.target.load() == t,
                   [&bx, t] { bx.target = t; });
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&chSelect));
}

void MixerView::bindStrip (Strip& s)
{
    auto& ch = engine.channel (s.index);
    const auto deckCol = Theme::get().deckColour (s.index);

    s.trim.setRange (-12.0, 12.0);
    s.trim.setDefault (0.0);
    s.trim.formatter = [] (double v) { return dbText (v); };
    s.trim.bind ({ [&ch] { return (double) ch.trimDb.load(); }, [&ch] (double v) { ch.trimDb = (float) v; } });

    auto eq = [] (Knob& k, std::atomic<float>& p)
    {
        k.setRange (0.0, 1.0);
        k.setDefault (0.5);
        k.setShowsKill (true);
        k.setKillOnDoubleClick (true);              // double-click: kill; again: back to the centre
        k.formatter = [] (double v) { return dbText (ChannelStrip::eqKnobToDb ((float) v)); };
        k.bind ({ [&p] { return (double) p.load(); }, [&p] (double v) { p = (float) v; } });
    };
    eq (s.hi, ch.eqHigh);
    eq (s.mid, ch.eqMid);
    eq (s.low, ch.eqLow);
    s.trim.setArcColour (colour (Col::cue));                  // gain: smaller and in its own colour, apart from the EQ
    s.trim.setTooltip ("Ganancia de canal (Gain)");
    s.hi.setTooltip ("EQ de agudos (High). Doble clic: corta la banda; otro doble clic: vuelve al centro"_u);
    s.mid.setTooltip ("EQ de medios (Mid). Doble clic: corta la banda; otro doble clic: vuelve al centro"_u);
    s.low.setTooltip ("EQ de graves (Low). Doble clic: corta la banda; otro doble clic: vuelve al centro"_u);

    s.color.setRange (-1.0, 1.0);
    s.color.setDefault (0.0);
    s.color.setArcColour (deckCol);
    s.color.formatter = [&ch] (double v)
    {
        if (! ch.colorOn.load()) return juce::String ("SIN COLOR FX");
        const auto c = (ChannelStrip::Color) ch.colorType.load();
        if (std::abs (v) <= 0.03) return juce::String ("OFF");
        const auto pct = juce::String ((int) std::round (std::abs (v) * 100)) + "%";
        if (c == ChannelStrip::Color::filter) return juce::String (v < 0 ? "LPF " : "HPF ") + pct;
        return juce::String (v < 0 ? "< " : "> ") + pct;
    };
    s.color.setTooltip ("COLOR: aplica el SOUND COLOR FX encendido (al centro no hace nada)"_u);
    s.color.bind ({ [&ch] { return (double) ch.filter.load(); }, [&ch] (double v) { ch.filter = (float) v; } });

    s.fader.setRange (0.0, 1.0);
    s.fader.setDefault (1.0);
    s.fader.setTicks (11);
    s.fader.bind ({ [&ch] { return (double) ch.fader.load(); }, [&ch] (double v) { ch.fader = (float) v; } });
    s.meter.setSource (&ch.meter);

    s.cue.setCaptionBesideIcon (true);
    s.cue.setTextType (Type::micro, Weight::bold);
    s.cue.setLitColour (colour (Col::cue));
    s.cue.onClick = [&ch] { ch.pfl = ! ch.pfl.load(); };

    s.assign.setCompact (true);
    s.assign.setLitColour (deckCol);
    s.assign.onChange = [&ch] (int v) { ch.xfAssign = v; };

    for (auto* c : std::initializer_list<juce::Component*> { &s.trim, &s.hi, &s.mid, &s.low, &s.color, &s.cue, &s.fader, &s.meter, &s.assign })
        addAndMakeVisible (c);
}

void MixerView::refresh()
{
    if (vdjShown) updateVdjLabels();
    const bool phonesOk = engine.hasHeadphoneOutput();
    if (shown != std::pair { engine.visibleDeck (0), engine.visibleDeck (1) })
    {
        resized();                                     // a side switched to deck 3 / 4 (or back)
        repaint();
    }

    for (auto& sp : strips)
    {
        auto& s = *sp;
        auto& ch = engine.channel (s.index);
        for (auto* k : { &s.trim, &s.hi, &s.mid, &s.low, &s.color })
            k->syncFromEngine();
        s.fader.syncFromEngine();
        s.meter.update();
        s.assign.setSelected (ch.xfAssign.load());
        s.cue.setToggleState (ch.pfl.load(), juce::dontSendNotification);
        s.cue.setEnabled (phonesOk);
        s.cue.setTooltip (phonesOk ? "CUE: pre-escucha en auriculares"
                                   : "Pre-escucha: requiere una interfaz con 4 salidas (activalas en Configuración › Audio)"_u);
    }

    // SOUND COLOR FX: the lit button follows the engine (a controller may change it too).
    {
        const auto& ch = engine.channel (0);
        colorSelected = ch.colorOn.load() ? ch.colorType.load() : -1;
        using C = ChannelStrip::Color;
        const C order[] = { C::space, C::dubEcho, C::sweep, C::noise, C::crush, C::filter };
        for (size_t k = 0; k < colorBtns.size(); ++k)
            colorBtns[k]->setToggleState ((int) order[k] == colorSelected, juce::dontSendNotification);
        colorParam.syncFromEngine();
    }

    // BEAT FX
    {
        auto& bx = engine.beatFx();
        const auto t = (BeatFx::Type) bx.type.load();
        const auto name = BeatFx::typeName (t), beat = BeatFx::paramText (t, bx.param.load());
        const auto target = AudioEngine::BeatFxSection::targetName (bx.target.load());
        if (name != shownFx || beat != shownBeat || target != shownTarget)
        {
            shownFx = name; shownBeat = beat; shownTarget = target;
            fxSelect.setButtonText (name);
            chSelect.setButtonText (bx.target.load() <= 1 ? "CH " + target : target);
            repaint (fxDisplay);
        }
        for (int k = 0; k < 3; ++k) bandBtns[(size_t) k]->setToggleState (bx.bands[(size_t) k].load(), juce::dontSendNotification);
        fxLevel.syncFromEngine();
        fxTime.syncFromEngine();
        const float tapped = bx.tapBpm.load();
        autoBtn.setToggleState (tapped <= 0.0f, juce::dontSendNotification);
        tapBtn.setToggleState (tapped > 0.0f, juce::dontSendNotification);
        tapBtn.setButtonText (tapped > 0.0f ? juce::String (tapped, 1) : juce::String ("TAP"));
        if ((int) t != lastFxType) { lastFxType = (int) t; xpad.refresh(); }
        // ON/OFF flashes while the effect is on, like the hardware button.
        const bool on = bx.on.load();
        const bool flash = on && (juce::Time::getMillisecondCounter() / 250) % 2 == 0;
        fxOn.setToggleState (on && ! flash ? true : on, juce::dontSendNotification);
        fxOn.setLitColour (flash ? colour (Col::clip).brighter (0.35f) : colour (Col::clip));
    }

    masterKnob.syncFromEngine();
    cueMix.syncFromEngine();
    phones.syncFromEngine();
    cueMix.setEnabled (phonesOk);
    phones.setEnabled (phonesOk);
    crossfader.syncFromEngine();
    curve.setSelected (engine.crossfaderCurve.load());
    masterMeter.update();

    limBtn.setToggleState (engine.limiter().enabled.load(), juce::dontSendNotification);
    // GAIN: its centre is the level auto-gain chose for this song (as rekordbox); the tooltip says how much.
    for (auto& sp : strips)
    {
        const float a = engine.autoGain.load() && engine.deck (sp->index).getTrack() != nullptr ? engine.channel (sp->index).autoTrimDb.load() : 0.0f;
        if (std::abs (a - sp->shownAutoGain) < 0.05f) continue;
        sp->shownAutoGain = a;
        juce::String tip = "Ganancia de canal (Gain)"_u;
        if (engine.autoGain.load())
            tip << "\nAuto-gain de este tema: "_u << (a > 0 ? "+" : "") << juce::String (a, 1) << " dB · la perilla al centro es ese nivel"_u;
        sp->trim.setTooltip (tip);
    }
    if (const bool se = engine.stemEq.load(); se != shownStemEq || eqModeBtn.getToggleState() != se)
    {
        shownStemEq = se;
        eqModeBtn.setToggleState (se, juce::dontSendNotification);
        for (auto& sp : strips)
        {
            sp->hi.setTooltip (se ? "Stems: hi-hats"_u : "EQ de agudos (High). Doble clic: corta la banda; otro doble clic: vuelve al centro"_u);
            sp->mid.setTooltip (se ? "Stems: a la izquierda saca la voz, a la derecha la melodía"_u : "EQ de medios (Mid). Doble clic: corta la banda; otro doble clic: vuelve al centro"_u);
            sp->low.setTooltip (se ? "Stems: beat (bombo y bajo)"_u : "EQ de graves (Low). Doble clic: corta la banda; otro doble clic: vuelve al centro"_u);
        }
    }
    const float gr = engine.limiter().drainReductionDb();
    const float newGr = juce::jmax (gr, grDb - 0.4f);            // ~24 dB/s fall
    if (std::abs (newGr - grDb) > 0.01f) { grDb = juce::jmax (0.0f, newGr); repaint (grArea); if (vdjShown && vdjTab == 3) repaint (maestroGr); }
    // Squashing: LIM turns red and says so (lower GAIN or the faders), like a mixer's red master.
    if (const bool hot = engine.limiter().enabled.load() && grDb > 3.0f; hot != limHot)
    {
        limHot = hot;
        limBtn.setLitColour (hot ? colour (Col::clip) : colour (Col::play));
        limBtn.setTooltip (hot ? "El limitador está aplastando el sonido: bajá GAIN o los faders"_u
                               : "Limitador master true-peak (look-ahead). Techo en Configuración › Interfaz"_u);
    }

    // Master clip gets an explicit text label, not just a red segment.
    if (masterMeter.isClipLit() != masterClipShown)
    {
        masterClipShown = masterMeter.isClipLit();
        repaint (clipLabelArea);
    }
}

void MixerView::setCentreView (juce::Component* c)
{
    if (c == centreView) return;
    // VIDEO on: the mixer goes to its Video tab; off: back to AUDIO.
    if (c != nullptr && centreView == nullptr) vdjTab = 1;
    else if (c == nullptr && vdjTab == 1) vdjTab = 0;
    if (centreView != nullptr) removeChildComponent (centreView);
    centreView = c;
    if (centreView != nullptr) addAndMakeVisible (centreView);
    resized();
    repaint();
}

void MixerView::resized()
{
    const ControlLayout::Scope controlLayout (*this, "mixer");
    if (vdjStyle)
    {
        setVdjVisibility (true);
        updateVdjLabels();
        layoutVirtualDj();
        return;
    }
    if (vdjShown) setVdjVisibility (false);
    if (centreView != nullptr) centreView->setVisible (true);
    auto r = getLocalBounds().reduced (Space::sm, Space::sm);

    // BEAT FX column on the right, full height (as on the mixer). A mixer panel too narrow for it
    // and two channels leaves it out, so the channels keep their knobs.
    if (const bool fits = wantBeatFx && getWidth() >= 340; fits != showBeatFx)
        applyBeatFxVisibility (fits);
    const int fxW = juce::jlimit (96, 124, r.getWidth() / 4);
    fxArea = showBeatFx ? r.removeFromRight (fxW) : juce::Rectangle<int>();
    if (showBeatFx) r.removeFromRight (Space::xs);

    // Under the channels, across: crossfader block, and above it SOUND COLOR FX.
    // The crossfader block: one row under the crossfader (assign · curve · assign) when it fits,
    // otherwise the assign switches above and the curve below.
    const bool xfOneRow = r.getWidth() >= 430;            // the curve (SUAVE · CORTE · POTENCIA) keeps its names
    auto xfBlock = r.removeFromBottom (xfOneRow ? 48 : 66);
    r.removeFromBottom (Space::xs);
    // With VIDEO, SOUND COLOR FX moves up into the band under the picture (see below), so the
    // channels keep the full height.
    const int colorH = juce::jlimit (50, 60, r.getHeight() / 6);
    colorArea = {};
    if (centreView == nullptr)
    {
        colorArea = r.removeFromBottom (colorH);
        r.removeFromBottom (Space::xs);
    }

    const int sideW = juce::jlimit (54, 66, r.getWidth() / 5);
    masterArea = r.removeFromLeft (sideW);
    r.removeFromLeft (Space::xs);

    // VIDEO: a band between the channels for the picture (the knobs keep their room).
    const int centreW = centreView != nullptr ? juce::jlimit (0, 320, r.getWidth() - Space::xs - 2 * 96) : 0;
    const int stripW = (r.getWidth() - Space::xs - centreW) / 2;
    const int knobCount = 5;

    shown = { engine.visibleDeck (0), engine.visibleDeck (1) };
    for (auto& sp : strips)
    {
        const bool on = engine.isVisible (sp->index);
        for (auto* c : std::initializer_list<juce::Component*> { &sp->trim, &sp->hi, &sp->mid, &sp->low, &sp->color, &sp->cue, &sp->fader, &sp->meter, &sp->assign })
            c->setVisible (on);
    }
    for (int i = 0; i < 2; ++i)
    {
        auto& s = side (i);
        auto col = i == 0 ? r.removeFromLeft (stripW) : r.removeFromRight (stripW);

        col.removeFromTop (16); // channel title painted

        // Fader (with its meter) beside the knobs, on the inner side: the knobs get the full height.
        const int faderColW = Size::faderWidth + 12;
        auto faderCol = i == 0 ? col.removeFromRight (faderColW) : col.removeFromLeft (faderColW);
        faderCol = faderCol.removeFromBottom (juce::jmin (faderCol.getHeight(), juce::jmax (110, faderCol.getHeight() * 13 / 20)));
        auto meterArea = i == 0 ? faderCol.removeFromRight (8) : faderCol.removeFromLeft (8);
        s.meter.setBounds (meterArea.reduced (1, 4));
        s.fader.setBounds (faderCol.withSizeKeepingCentre (Size::faderWidth, faderCol.getHeight()));

        auto cueRow = col.removeFromBottom (Size::controlSm);
        s.cue.setBounds (cueRow.withSizeKeepingCentre (juce::jmin (60, cueRow.getWidth()), Size::controlSm));
        col.removeFromBottom (Space::xs);
        // The five knobs spread over the whole column (a tall mixer has no empty band under COLOR);
        // the dials grow with the room, up to a comfortable size.
        const int rowH = juce::jmax (24, col.getHeight() / knobCount);
        const int kh = juce::jlimit (24, 76, juce::jmin (rowH, col.getWidth() - 4));
        // A short mixer (a small panel): every dial the same size, the column even. GAIN and COLOR
        // a size smaller only when there is room for the EQ to stand out without the column looking uneven.
        const bool even = kh < 44;
        const int dial = even ? juce::jlimit (20, 64, juce::jmin ((col.getHeight() - 13) / knobCount, col.getWidth() - 4)) : kh;
        for (auto* k : { &s.trim, &s.hi, &s.mid, &s.low, &s.color })
        {
            k->setLabelPosition (Knob::LabelPosition::below);
            if (even)
            {
                // COLOR's row also holds its caption (13 px), so its dial matches the others.
                const int h = k == &s.color ? dial + 13 : dial;
                k->setBounds (col.removeFromTop (h).withSizeKeepingCentre (col.getWidth(), h));
                continue;
            }
            // EQ centred and full size; GAIN and COLOR the same smaller dial (COLOR adds its 13 px caption).
            const int small = kh * 7 / 10;
            const int h = k == &s.trim ? small : k == &s.color ? small + 13 : kh;
            k->setBounds (col.removeFromTop (rowH).withSizeKeepingCentre (col.getWidth(), h));
        }
    }

    // The free space above the faders, between the channels: the OpenMix mark.
    {
        const auto& f0 = side (0).fader;
        const auto& f1 = side (1).fader;
        const int left = f0.getX() - 6, right = f1.getRight() + 6;
        logoArea = juce::Rectangle<int> (left, side (0).trim.getY(), right - left, juce::jmin (f0.getY(), f1.getY()) - side (0).trim.getY() - Space::sm);
        // STEMS (EQ mode) just under the mark, between the two channels' EQ knobs.
        const int bw = juce::jmin (juce::jmax (40, logoArea.getWidth()), 56), bh = Size::controlSm - 6;
        auto btn = logoArea.removeFromBottom (bh).withSizeKeepingCentre (bw, bh);
        eqModeBtn.setBounds (btn);
        eqModeBtn.setVisible (logoArea.getWidth() > 0);
        if (centreView != nullptr)
        {
            // VIDEO: the master picture takes the whole top of the centre, over the faders too (from the
            // inner edge of one channel's knobs to the other's), as large as fits; the faders get shorter
            // and start under it. Between the faders, STEMS and SOUND COLOR FX, centred.
            auto& m0 = side (0).meter;
            auto& m1 = side (1).meter;
            const int l = f0.getX() - 2, rr = f1.getRight() + 2;
            const int top = side (0).trim.getY(), bottom = f0.getBottom();
            const int wide = juce::jmax (0, rr - l);
            const int minFader = 96;
            const int monitorH = juce::jlimit (0, juce::jmax (0, bottom - top - minFader - Space::sm),
                                               wide * 9 / 16 + Size::controlSm + 3);
            centreView->setBounds (l, top, wide, monitorH);

            const int faderTop = top + monitorH + Space::sm;
            for (int i = 0; i < 2; ++i)
            {
                auto& s = side (i);
                s.fader.setBounds (s.fader.getX(), faderTop, s.fader.getWidth(), bottom - faderTop);
                s.meter.setBounds (s.meter.getX(), faderTop + 3, s.meter.getWidth(), juce::jmax (0, bottom - faderTop - 6));
            }

            const int il = m0.getRight() + 4, ir = m1.getX() - 4;
            auto band = juce::Rectangle<int> (il, faderTop, juce::jmax (0, ir - il), bottom - faderTop);
            auto stack = band.withSizeKeepingCentre (band.getWidth(), juce::jmin (band.getHeight(), bh + Space::md + colorH));
            eqModeBtn.setBounds (stack.removeFromTop (bh).withSizeKeepingCentre (bw, bh));
            stack.removeFromTop (Space::md);
            colorArea = stack;
        }
    }

    // SOUND COLOR FX: six buttons (two rows) and PARAMETER
    {
        auto c = colorArea;
        c.removeFromTop (12);                                   // caption
        const int kw = juce::jmin (78, c.getWidth() / 4);
        // Short names (SPACE, CRUSH…): the six buttons stay compact, about as wide as the video picture,
        // with PARAMETER right beside them, the group centred.
        const int buttonsW = juce::jmin (c.getWidth() - kw - Space::xs, 264);
        c = c.withSizeKeepingCentre (buttonsW + Space::xs + kw, c.getHeight());
        colorParam.setBounds (c.removeFromRight (kw));
        c.removeFromRight (Space::xs);
        const int bh = (c.getHeight() - 2) / 2, bw = (c.getWidth() - 2 * 2) / 3;
        for (size_t k = 0; k < colorBtns.size(); ++k)
        {
            const int row = (int) k / 3, colIx = (int) k % 3;
            colorBtns[k]->setBounds (c.getX() + colIx * (bw + 2), c.getY() + row * (bh + 2), bw, bh);
        }
    }

    // MASTER / HEADPHONES column
    {
        auto m = masterArea;
        m.removeFromTop (16);
        masterKnob.setBounds (m.removeFromTop (46).withSizeKeepingCentre (m.getWidth(), 44));
        m.removeFromTop (Space::xs);
        auto limRow = m.removeFromTop (18);
        limBtn.setBounds (limRow.removeFromLeft (28));
        limRow.removeFromLeft (3);
        grArea = limRow.reduced (0, 5);
        m.removeFromTop (Space::xs);
        clipLabelArea = m.removeFromTop (14);
        // Headphones: two dials with their captions, never squeezed to dots; the meter takes what is left.
        phonesArea = m.removeFromBottom (juce::jlimit (14 + 2 * 36, 14 + 2 * 44, m.getHeight() - 40));
        masterMeter.setBounds (m.withSizeKeepingCentre (14, m.getHeight() - 8));

        auto p = phonesArea;
        p.removeFromTop (14);
        const int kh = juce::jlimit (36, 46, p.getHeight() / 2);
        phones.setBounds (p.removeFromTop (kh).withSizeKeepingCentre (p.getWidth(), kh));
        cueMix.setBounds (p.removeFromTop (kh).withSizeKeepingCentre (p.getWidth(), kh));
    }

    // BEAT FX column
    if (showBeatFx)
    {
        // Top to bottom, in groups with one rhythm (xs inside a group, md between groups):
        // the beat display with its arrows · effect and channel · frequency bands, AUTO/TAP ·
        // TIME and LEVEL/DEPTH · beat pad and ON/OFF.
        auto f = fxArea;
        f.removeFromTop (18);                                   // caption
        fxDisplay = f.removeFromTop (40);
        {
            auto d = fxDisplay.reduced (Space::xxs);
            beatDown.setBounds (d.removeFromLeft (22));
            beatUp.setBounds (d.removeFromRight (22));
        }
        f.removeFromTop (Space::xs);
        fxSelect.setBounds (f.removeFromTop (Size::controlSm));
        f.removeFromTop (Space::xs);
        chSelect.setBounds (f.removeFromTop (Size::controlSm));
        f.removeFromTop (Space::md);
        auto bands = f.removeFromTop (Size::controlSm);
        const int bw = (bands.getWidth() - 2 * Space::xxs) / 3;
        for (int k = 0; k < 3; ++k)
        {
            bandBtns[(size_t) k]->setBounds (k == 2 ? bands : bands.removeFromLeft (bw));
            bands.removeFromLeft (Space::xxs);
        }
        f.removeFromTop (Space::xs);
        auto tapRow = f.removeFromTop (Size::controlSm);
        autoBtn.setBounds (tapRow.removeFromLeft ((tapRow.getWidth() - Space::xxs) / 2));
        tapRow.removeFromLeft (Space::xxs);
        tapBtn.setBounds (tapRow);

        fxOn.setBounds (f.removeFromBottom (Size::controlLg));
        f.removeFromBottom (Space::xs);
        xpad.setBounds (f.removeFromBottom (26));
        f.removeFromBottom (Space::md);
        f.removeFromTop (Space::md);
        // TIME over LEVEL/DEPTH, same size, centred in what is left.
        const int kh = juce::jlimit (36, juce::jmin (76, f.getWidth()), f.getHeight() / 2);
        auto knobs = f.withSizeKeepingCentre (f.getWidth(), juce::jmin (f.getHeight(), 2 * kh));
        fxTime.setBounds (knobs.removeFromTop (knobs.getHeight() / 2));
        fxLevel.setBounds (knobs);
    }

    // Crossfader block: short, as on a club mixer, centred.
    {
        auto x = xfBlock;
        if (xfOneRow)
        {
            auto xfRow = x.removeFromTop (24);
            crossfader.setBounds (xfRow.withSizeKeepingCentre (juce::jmin (xfRow.getWidth() - 2 * Space::md, 240), 24));
            x.removeFromTop (Space::xs);
            auto row = x.removeFromTop (20).reduced (Space::md, 0);
            const int cw = juce::jmin (200, row.getWidth() - 2 * (90 + Space::sm));
            const int aw = juce::jmin (110, (row.getWidth() - cw) / 2 - Space::sm);
            side (0).assign.setBounds (row.removeFromLeft (aw));
            side (1).assign.setBounds (row.removeFromRight (aw));
            curve.setBounds (row.withSizeKeepingCentre (cw, 18));
        }
        else
        {
            auto assignRow = x.removeFromTop (20);
            const int aw = juce::jmin (110, assignRow.getWidth() / 2 - Space::xs);
            side (0).assign.setBounds (assignRow.removeFromLeft (assignRow.getWidth() / 2).withSizeKeepingCentre (aw, 20));
            side (1).assign.setBounds (assignRow.withSizeKeepingCentre (aw, 20));
            x.removeFromTop (Space::xs);
            auto xfRow = x.removeFromTop (24);
            crossfader.setBounds (xfRow.withSizeKeepingCentre (juce::jmin (xfRow.getWidth() - 2 * Space::md, 240), 24));
            curve.setBounds (x.withSizeKeepingCentre (juce::jmin (190, x.getWidth()), 16));
        }
    }
}

void MixerView::paint (juce::Graphics& g)
{
    g.fillAll (colour (Col::bgRaised));
    if (vdjShown)
    {
        // VirtualDJ's mixer: the tab row, the darker centre panel (GAIN, faders, meters) and the crossfader box.
        g.setColour (colour (Col::bgPanel));
        g.fillRoundedRectangle (vdjTabRow.toFloat(), 3.0f);
        if (vdjTab == 0 && ! vdjCentre.isEmpty())
        {
            g.setColour (colour (Col::bgPanel).withAlpha (0.7f));
            g.fillRoundedRectangle (vdjCentre.toFloat().reduced (0.0f, 0.0f), 4.0f);
            g.setColour (colour (Col::line));
            g.drawRoundedRectangle (vdjCentre.toFloat().reduced (0.5f), 4.0f, 1.0f);
        }
        g.setColour (colour (Col::line));
        g.drawRoundedRectangle (vdjXfBox.toFloat().reduced (0.5f), 4.0f, 1.0f);
        if (vdjTab == 2)
        {
            Text::caption (g, "CANAL EN EL CROSSFADER", side (0).assign.getBounds().translated (0, -14).withHeight (12).withWidth (getWidth()).toFloat(), colour (Col::textTertiary));
            Text::caption (g, "CURVA DEL CROSSFADER", curve.getBounds().translated (0, -14).withHeight (12).toFloat(), colour (Col::textTertiary));
        }
        if (vdjTab == 3)
        {
            const char* titles[2] = { "SALIDA", "AURICULARES" };
            for (int k = 0; k < 2; ++k)
            {
                if (maestroBox[k].isEmpty()) continue;
                g.setColour (colour (Col::bgField).withAlpha (0.5f));
                g.fillRoundedRectangle (maestroBox[k].toFloat(), 4.0f);
                g.setColour (colour (Col::line));
                g.drawRoundedRectangle (maestroBox[k].toFloat().reduced (0.5f), 4.0f, 1.0f);
                Text::caption (g, titles[k], maestroBox[k].reduced (8, 3).withHeight (13).toFloat(), colour (Col::textTertiary));
            }
            // How much the limiter is taking off right now (red when it squashes).
            const juce::String gr = ! engine.limiter().enabled.load() ? juce::String ("APAGADO")
                                  : grDb < 0.1f ? juce::String ("0 dB") : "-" + juce::String (grDb, 1) + " dB";
            Text::draw (g, gr, maestroGr.toFloat(), font (Type::caption, Weight::bold),
                        grDb > 3.0f ? colour (Col::clip) : colour (Col::textSecondary), juce::Justification::centred);
        }
        return;
    }
    auto r = getLocalBounds().reduced (Space::sm, Space::sm);

    for (auto& sp : strips)
    {
        if (! engine.isVisible (sp->index)) continue;
        const auto b = sp->trim.getBounds();
        // A narrow strip (a small panel) shows only the number, so it never runs into MASTER.
        const int tw = juce::jlimit (16, 60, b.getWidth() + 8);
        auto title = juce::Rectangle<int> (b.getCentreX() - tw / 2, r.getY(), tw, 14).toFloat();
        Text::draw (g, (tw < 40 ? juce::String() : juce::String ("CH ")) + juce::String (sp->index + 1), title, font (Type::caption, Weight::bold),
                    Theme::get().deckColour (sp->index), juce::Justification::centred);
    }

    if (centreView == nullptr && logoArea.getWidth() > 20 && logoArea.getHeight() > 20)
    {
        static const auto logo = juce::ImageCache::getFromMemory (BinaryData::logomark_png, BinaryData::logomark_pngSize);
        if (logo.isValid())
        {
            const float side = (float) juce::jmin (logoArea.getWidth(), logoArea.getHeight(), 96) * 0.85f;
            const float w = side * (float) logo.getWidth() / (float) juce::jmax (1, logo.getHeight());
            g.setOpacity (0.9f);
            g.drawImage (logo, juce::Rectangle<float> (w, side).withCentre (logoArea.toFloat().getCentre()), juce::RectanglePlacement::centred);
            g.setOpacity (1.0f);
        }
    }

    Text::caption (g, "MASTER", masterArea.withHeight (14).toFloat(), colour (Col::textSecondary));
    if (showBeatFx)
        Text::caption (g, "BEAT FX", fxArea.withHeight (14).toFloat(), colour (Col::textSecondary));
    Text::caption (g, "SOUND COLOR FX", colorArea.withHeight (12).toFloat(), colour (Col::textTertiary));

    // BEAT FX display: the beat, large and centred between its arrows; under it, where the
    // effect sits. The effect itself is the selector below.
    if (showBeatFx && ! fxDisplay.isEmpty())
    {
        auto d = fxDisplay.toFloat();
        const bool on = engine.beatFx().on.load();
        g.setColour (colour (Col::bgField));
        g.fillRoundedRectangle (d, Radius::lg);
        g.setColour (on ? colour (Col::clip).withAlpha (0.7f) : colour (Col::line));
        g.drawRoundedRectangle (d.reduced (0.5f), Radius::lg, 1.0f);
        auto in = d.reduced (24.0f, 3.0f);
        Text::draw (g, shownBeat, in.removeFromTop (in.getHeight() * 0.62f), font (Type::deckTitle, Weight::bold),
                    on ? colour (Col::clip) : colour (Col::textPrimary), juce::Justification::centredBottom);
        Text::draw (g, "BEAT", in, font (Type::micro, Weight::bold), colour (Col::textTertiary), juce::Justification::centred);
    }

    // Limiter gain reduction: bar grows right-to-left, 0…12 dB.
    if (! grArea.isEmpty())
    {
        auto bar = grArea.toFloat();
        g.setColour (colour (Col::bgField));
        g.fillRoundedRectangle (bar, 1.5f);
        if (grDb > 0.05f && engine.limiter().enabled.load())
        {
            const float w = juce::jlimit (0.0f, 1.0f, grDb / 12.0f) * bar.getWidth();
            g.setColour (grDb > 6.0f ? colour (Col::warning) : colour (Col::play));
            g.fillRoundedRectangle (bar.withLeft (bar.getRight() - juce::jmax (2.0f, w)), 1.5f);
        }
    }
    if (masterClipShown)
    {
        auto c = clipLabelArea.toFloat().withSizeKeepingCentre (40, 13);
        g.setColour (colour (Col::clip));
        g.fillRoundedRectangle (c, 2.0f);
        Text::draw (g, "CLIP", c, font (Type::micro, Weight::bold), juce::Colours::white, juce::Justification::centred, false);
    }
    Text::caption (g, "AURIC.", phonesArea.withHeight (14).toFloat(),
                   colour (engine.hasHeadphoneOutput() ? Col::textTertiary : Col::textDisabled));

    // Hairlines separating the master and BEAT FX columns
    g.setColour (colour (Col::line));
    g.fillRect (masterArea.getRight() + Space::xs / 2, r.getY(), 1, masterArea.getBottom() - r.getY());
    if (showBeatFx) g.fillRect (fxArea.getX() - Space::xs / 2 - 1, r.getY(), 1, r.getHeight());
    g.fillRect (getLocalBounds().removeFromLeft (1));
    g.fillRect (getLocalBounds().removeFromRight (1));
}

} // namespace om
