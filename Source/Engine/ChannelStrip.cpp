#include "ChannelStrip.h"

namespace om
{

float ChannelStrip::eqKnobToDb (float v) noexcept
{
    if (v <= 0.005f) return -100.0f;                 // kill
    if (v < 0.5f)    return juce::jmap (v, 0.0f, 0.5f, -36.0f, 0.0f);
    return juce::jmap (v, 0.5f, 1.0f, 0.0f, 6.0f);
}

float ChannelStrip::eqKnobToGain (float v) noexcept
{
    const auto db = eqKnobToDb (v);
    return db <= -99.0f ? 0.0f : juce::Decibels::decibelsToGain (db);
}

void ChannelStrip::prepare (double sampleRate, int maxBlock)
{
    colorFx.prepare (sampleRate, juce::jmax (1, maxBlock));
    {
        juce::dsp::ProcessSpec bs { sampleRate, (juce::uint32) juce::jmax (1, maxBlock), 2 };
        bandSvf.prepare (bs);
        bandSvf.setType (juce::dsp::StateVariableTPTFilterType::bandpass);
        bandSvf.setResonance (2.0f);
        bandMix.reset (sampleRate, 0.02);
    }
    sr = sampleRate;
    juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) juce::jmax (1, maxBlock), 2 };

    lowSplit.prepare (spec);   lowSplit.setCutoffFrequency (300.0f);
    highSplit.prepare (spec);  highSplit.setCutoffFrequency (3000.0f);
    lowAllpass.prepare (spec); lowAllpass.setCutoffFrequency (3000.0f);
    lowAllpass.setType (juce::dsp::LinkwitzRileyFilterType::allpass);

    svf.prepare (spec);
    svf.setResonance (0.95f);
    svf2.prepare (spec);
    svf2.setResonance (0.7071f);

    for (auto* s : { &gLow, &gMid, &gHigh, &gTrim, &filterMix, &eqMix })
        s->reset (sampleRate, 0.02);

    gLow.setCurrentAndTargetValue (1.0f);
    gMid.setCurrentAndTargetValue (1.0f);
    gHigh.setCurrentAndTargetValue (1.0f);
    gTrim.setCurrentAndTargetValue (1.0f);
    filterMix.setCurrentAndTargetValue (0.0f);
    eqMix.setCurrentAndTargetValue (0.0f);
}

juce::String ChannelStrip::colorName (Color c)
{
    switch (c)
    {
        case Color::filter:  return "FILTER";
        case Color::space:   return "SPACE";
        case Color::dubEcho: return "DUB ECHO";
        case Color::sweep:   return "SWEEP";
        case Color::noise:   return "NOISE";
        case Color::crush:   return "CRUSH";
        case Color::numColors: break;
    }
    return {};
}

void ChannelStrip::processPreFader (float* l, float* r, int n, double deckBpm)
{
    gTrim.setTargetValue (juce::Decibels::decibelsToGain (trimDb.load() + autoTrimDb.load()));
    const bool flat = eqFlat.load();
    gLow.setTargetValue  (flat ? 1.0f : eqKnobToGain (eqLow.load()));
    gMid.setTargetValue  (flat ? 1.0f : eqKnobToGain (eqMid.load()));
    gHigh.setTargetValue (flat ? 1.0f : eqKnobToGain (eqHigh.load()));
    // With the three bands centred (±0.25 dB, a physical knob is never exactly at 12 o'clock) the
    // signal skips the crossover: splitting and summing the bands is flat in level but turns the
    // phase, and on loud masters that raises the peaks several dB and feeds the limiter.
    {
        auto off = [] (float g) { return std::abs (g - 1.0f) > 0.03f; };
        eqMix.setTargetValue (! flat && (off (eqKnobToGain (eqLow.load())) || off (eqKnobToGain (eqMid.load())) || off (eqKnobToGain (eqHigh.load()))) ? 1.0f : 0.0f);
    }

    // Sound Color: each colour also uses part of the filter (as on club mixers).
    const auto color = (Color) colorType.load();
    const float knob = colorOn.load() ? filter.load() : 0.0f;
    const float prm = colorParam.load();
    if (std::abs (prm - lastParam) > 1.0e-4f)
    {
        svf.setResonance (0.7f + prm * 1.6f);                    // FILTER: resonance
        lastParam = prm;
    }
    float fk = knob;
    switch (color)
    {
        case Color::space: case Color::crush: fk = knob * 0.5f; break;
        case Color::dubEcho: fk = knob * 0.4f; break;
        case Color::sweep: case Color::noise: fk = 0.0f; break;
        case Color::filter: case Color::numColors: break;
    }

    // Filter: dead zone around centre means "off"; crossfade avoids clicks on mode change.
    const bool filterOn = std::abs (fk) > 0.03f;
    filterMix.setTargetValue (filterOn ? 1.0f : 0.0f);

    if (filterOn)
    {
        const bool hp = fk > 0.0f;
        if ((lastFilterKnob > 0.0f) != hp || std::abs (lastFilterKnob) <= 0.03f)
            for (auto* f : { &svf, &svf2 })
                f->setType (hp ? juce::dsp::StateVariableTPTFilterType::highpass
                               : juce::dsp::StateVariableTPTFilterType::lowpass);

        // All the way down (LPF) or up (HPF) the channel is almost silent, as on a Pioneer mixer.
        const float a = std::abs (fk);
        const float cutoff = hp ? 20.0f * std::pow (18000.0f / 20.0f, a)
                                : 20000.0f * std::pow (25.0f / 20000.0f, a);
        for (auto* f : { &svf, &svf2 })
            f->setCutoffFrequency (juce::jlimit (20.0f, (float) (sr * 0.45), cutoff));
        lastFilterKnob = fk;
    }

    float* ch[2] = { l, r };
    for (int i = 0; i < n; ++i)
    {
        const float trim = gTrim.getNextValue();
        const float glo = gLow.getNextValue(), gmi = gMid.getNextValue(), ghi = gHigh.getNextValue();
        const float fm = filterMix.getNextValue();
        const float em = eqMix.getNextValue();

        for (int c = 0; c < 2; ++c)
        {
            const float x = ch[c][i] * trim;
            float lo, rest, mid, hi;
            lowSplit.processSample (c, x, lo, rest);
            highSplit.processSample (c, rest, mid, hi);
            lo = lowAllpass.processSample (c, lo);
            float y = lo * glo + mid * gmi + hi * ghi;
            y = x + em * (y - x);

            if (fm > 0.0f)
                y = y + fm * (svf2.processSample (c, svf.processSample (c, y)) - y);

            ch[c][i] = y;
        }
    }

    // Colour effect proper (Filter colour is the SVF above).
    if (color != (Color) lastColor)
    {
        colorFx.enabled = false;
        lastColor = (int) color;
    }
    const float amt = std::abs (knob);
    const bool on = color != Color::filter && amt > 0.03f;
    switch (color)
    {
        case Color::space:   colorFx.type = (int) FxUnit::Type::reverb;     colorFx.param = 0.5f + 0.5f * prm; colorFx.wet = amt * 0.85f; break;
        case Color::dubEcho: colorFx.type = (int) FxUnit::Type::tapeEcho;   colorFx.param = 0.5f; colorFx.feedback = 0.4f + 0.45f * prm; colorFx.wet = amt; break;
        case Color::noise:   colorFx.type = (int) FxUnit::Type::noise;      colorFx.param = (knob + 1.0f) * 0.5f; colorFx.wet = amt * 0.6f * (0.25f + 1.5f * prm); break;   // PARAMETER: noise volume
        case Color::crush:   colorFx.type = (int) FxUnit::Type::bitcrusher; colorFx.param = juce::jmin (1.0f, amt * (0.5f + prm)); colorFx.wet = juce::jmin (1.0f, amt * 1.5f); break;
        case Color::sweep: case Color::filter: case Color::numColors: break;
    }
    colorFx.enabled = on && color != Color::sweep;
    colorFx.process (l, r, n, deckBpm);

    // SWEEP: left = band-stop that widens as you turn, right = band-pass that narrows;
    // PARAMETER = the centre frequency. (SVF: x − R2·bp is a true notch, R2·bp a unity band-pass.)
    const bool sweep = color == Color::sweep && amt > 0.03f;
    bandMix.setTargetValue (sweep ? juce::jmin (1.0f, amt * 3.0f) : 0.0f);
    if (sweep || bandMix.isSmoothing() || bandMix.getCurrentValue() > 0.0f)
    {
        if (sweep) sweepPass = knob > 0.0f;
        const float q = sweepPass ? 0.5f + 7.5f * amt * amt          // narrower to the right
                                  : 5.0f * std::pow (0.08f, amt);    // wider to the left
        bandSvf.setResonance (juce::jmax (0.3f, q));
        bandSvf.setCutoffFrequency (juce::jlimit (60.0f, (float) sr * 0.42f, 150.0f * std::pow (2.0f, prm * 6.5f)));
        const float r2 = 1.0f / juce::jmax (0.3f, q);
        for (int i = 0; i < n; ++i)
        {
            const float m = bandMix.getNextValue();
            const float bl = bandSvf.processSample (0, l[i]) * r2, br = bandSvf.processSample (1, r[i]) * r2;
            const float yl = sweepPass ? bl * 1.25f : l[i] - bl, yr = sweepPass ? br * 1.25f : r[i] - br;
            l[i] += (yl - l[i]) * m;
            r[i] += (yr - r[i]) * m;
        }
    }
}

float ChannelStrip::postFaderGain (float x, int curve) const noexcept
{
    return faderGain() * crossfaderGain (x, curve);
}

float ChannelStrip::faderGain() const noexcept
{
    return faderToGain (fader.load());
}

float ChannelStrip::crossfaderGain (float x, int curve) const noexcept
{
    const auto assign = (XfAssign) xfAssign.load();
    if (assign == XfAssign::thru)
        return 1.0f;

    // x: −1 (full A) … +1 (full B). t = how far toward the opposite side.
    const float t = assign == XfAssign::a ? (x + 1.0f) * 0.5f : (1.0f - x) * 0.5f;
    float g;
    switch (curve)
    {
        case 1:  g = t < 0.97f ? 1.0f : 0.0f;  break;                                  // sharp (scratch)
        case 2:  g = std::cos (t * juce::MathConstants<float>::halfPi); break;         // constant power
        default: g = juce::jlimit (0.0f, 1.0f, 2.0f * (1.0f - t)); break;              // dipless
    }
    return g;
}

} // namespace om
