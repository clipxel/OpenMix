#include "Actions.h"
#include "../Common/Strings.h"
#include "../UI/Theme/Theme.h"

namespace om
{

Actions::Actions (AudioEngine& e, Hooks h) : engine (e), hooks (std::move (h))
{
    build();
}

const ActionInfo* Actions::find (const juce::String& id) const
{
    auto it = entries.find (id);
    return it != entries.end() ? &it->second.info : nullptr;
}

void Actions::add (ActionInfo info, std::function<void (int, float)> run, std::function<bool (int)> led,
                   std::function<float (int)> value)
{
    infos.push_back (info);
    entries[info.id] = { info, std::move (run), std::move (led), std::move (value) };
}

void Actions::trigger (const juce::String& id, int deck, float value)
{
    auto it = entries.find (id);
    if (it == entries.end())
        return;
    if (it->second.info.perDeck && ! juce::isPositiveAndBelow (deck, AudioEngine::numDecks))
        return;
    it->second.run (deck, value);
}

Actions::Led Actions::ledLevel (const juce::String& id, int deck) const
{
    auto it = entries.find (id);
    if (it == entries.end() || ! (it->second.led || it->second.level))
        return Led::off;
    if (it->second.info.perDeck && ! juce::isPositiveAndBelow (deck, AudioEngine::numDecks))
        return Led::off;
    if (it->second.level)
        return it->second.level (deck);
    return it->second.led (deck) ? Led::on : Led::off;
}

bool Actions::blinkPhase (int deck) const
{
    if (juce::isPositiveAndBelow (deck, AudioEngine::numDecks))
    {
        auto& k = engine.deck (deck);
        const auto grid = k.getGrid();
        if (k.isPlaying() && grid.isValid())
        {
            const double beat = grid.beatAt (k.getPosition());
            return beat - std::floor (beat) < 0.5;
        }
    }
    return (juce::Time::getMillisecondCounter() / 250) % 2 == 0;
}

float Actions::meterLevel (int deck)
{
    auto& m = deck < 0 ? engine.masterMeter() : engine.channel (juce::jlimit (0, AudioEngine::numDecks - 1, deck)).meter;
    auto& held = vu[(size_t) (deck < 0 ? AudioEngine::numDecks : juce::jlimit (0, AudioEngine::numDecks - 1, deck))];
    const float peak = m.drainController();
    const float db = juce::Decibels::gainToDecibels (peak, -60.0f);
    const float now = juce::jlimit (0.0f, 1.0f, (db + 36.0f) / 36.0f);     // −36 dB … 0 dB
    held = juce::jmax (now, held - 0.04f);                                 // smooth fall-off per frame
    return held;
}

void Actions::setLevel (const juce::String& id, std::function<Led (int)> fn)
{
    auto it = entries.find (id);
    if (it != entries.end())
        it->second.level = std::move (fn);
}

bool Actions::isActive (const juce::String& id, int deck) const
{
    auto it = entries.find (id);
    if (it == entries.end()) return false;
    if (it->second.info.perDeck && ! juce::isPositiveAndBelow (deck, AudioEngine::numDecks)) return false;
    if (it->second.led) return it->second.led (deck);
    return it->second.level && it->second.level (deck) == Led::on;
}

void Actions::setColour (const juce::String& id, std::function<juce::Colour (int)> fn)
{
    auto it = entries.find (id);
    if (it != entries.end())
        it->second.colour = std::move (fn);
}

juce::Colour Actions::ledColour (const juce::String& id, int deck) const
{
    auto it = entries.find (id);
    if (it == entries.end() || ! it->second.colour)
        return {};
    if (it->second.info.perDeck && ! juce::isPositiveAndBelow (deck, AudioEngine::numDecks))
        return {};
    return it->second.colour (deck);
}

// Tempo: within ±0.25 BPM (also at double / half tempo) is "ok". Phase: only once on tempo and both
// decks play; within 2 % of a beat is "ok".
Actions::Guide Actions::tempoGuide (int d) const
{
    auto& me = engine.deck (d);
    auto& other = engine.deck (engine.otherDeck (d));
    double a = me.getEffectiveBpm(), b = other.getEffectiveBpm();
    if (! me.hasTrack() || ! other.hasTrack() || a < 1.0 || b < 1.0)
        return Guide::none;
    if (a / b > 1.5) a *= 0.5;
    else if (b / a > 1.5) a *= 2.0;
    const double diff = a - b;
    return diff < -0.25 ? Guide::faster : diff > 0.25 ? Guide::slower : Guide::ok;
}

Actions::Guide Actions::phaseGuide (int d) const
{
    if (tempoGuide (d) != Guide::ok)
        return Guide::none;
    auto& me = engine.deck (d);
    auto& other = engine.deck (engine.otherDeck (d));
    const auto gm = me.getGrid(), go = other.getGrid();
    if (! me.isPlaying() || ! other.isPlaying() || ! gm.isValid() || ! go.isValid())
        return Guide::none;
    double bm = gm.beatAt (me.getPosition()), bo = go.beatAt (other.getPosition());
    const double ratio = me.getEffectiveBpm() / juce::jmax (1.0, other.getEffectiveBpm());
    if (ratio > 1.5) bo *= 2.0; else if (ratio < 0.67) bm *= 2.0;
    double diff = (bm - std::floor (bm)) - (bo - std::floor (bo));
    if (diff < -0.5) diff += 1.0;
    if (diff > 0.5) diff -= 1.0;
    return std::abs (diff) < 0.02 ? Guide::ok : diff < 0.0 ? Guide::faster : Guide::slower;
}

float Actions::currentValue (const juce::String& id, int deck) const
{
    auto it = entries.find (id);
    if (it == entries.end() || ! it->second.value)
        return -1.0f;
    if (it->second.info.perDeck && ! juce::isPositiveAndBelow (deck, AudioEngine::numDecks))
        return -1.0f;
    return it->second.value (deck);
}

float Actions::platterTurn (int deck) const
{
    const auto& k = engine.deck (deck);
    if (! k.hasTrack()) return 0.0f;
    const double turns = k.getPosition() / 1.8;           // 33⅓ rpm: one turn every 1.8 s of the record
    return (float) (turns - std::floor (turns));
}

void Actions::tick()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    for (size_t d = 0; d < (size_t) AudioEngine::numDecks; ++d)
        if (spinOut[d] && (now - lastTurnMs[d] > 60.0                          // the platter stopped
                           || (turnSpeed[d] > 0.0 && turnSpeed[d] < 1.2)))    // or turns forward at about play speed
        {
            spinOut[d] = false;
            engine.deck ((int) d).setScratching (false);
        }
    for (int d = 0; d < AudioEngine::numDecks; ++d)
        if (lastJogMs[(size_t) d] > 0.0 && now - lastJogMs[(size_t) d] > 60.0)
        {
            engine.deck (d).jogBend (0.0);
            lastJogMs[(size_t) d] = 0.0;
        }
}

//==============================================================================
void Actions::build()
{
    using T = ControlType;
    auto deck = [this] (int d) -> Deck& { return engine.deck (d); };
    auto pressed = [] (float v) { return v > 0.5f; };

    // Transport --------------------------------------------------------------
    add ({ "play_pause", "Play / Pause", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).togglePlay(); },
         [=] (int d) { return deck (d).isPlaying(); });

    add ({ "cue_button", "Cue", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).cueDown(); else deck (d).cueUp(); },
         [=] (int d) { auto& k = deck (d); return k.hasTrack() && ! k.isPlaying() && std::abs (k.getPosition() - k.getCuePoint()) < 0.02; });

    add ({ "goto_cue_stop", "Volver al cue y parar", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) { deck (d).setPlaying (false); deck (d).seek (deck (d).getCuePoint()); } });

    add ({ "sync", "Sync", "Transporte", T::button },
         [=] (int d, float v) { if (v > 0.5f) deck (d).syncPress(); else deck (d).syncRelease(); },
         [=] (int d) { return deck (d).isSyncOn(); });

    add ({ "tap_tempo", "TAP: un toque acomoda la grilla ahí; 4 o más fijan el BPM", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).tapTempo(); });
    // The same on the deck shown on that side (decks 1 / 3 on the left, 2 / 4 on the right): the FX TAP of
    // 4-deck controllers, whose deck field names the side.
    add ({ "tap_tempo_side", "TAP del lado (deck a la vista): grilla y BPM", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) engine.deck (engine.visibleDeck (juce::jlimit (0, 1, d % 2))).tapTempo(); });

    add ({ "reverse", "Reverse", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setReverse (! deck (d).isReverse()); },
         [=] (int d) { return deck (d).isReverse(); });

    add ({ "censor", "Censor (mantener)", "Transporte", T::button },
         [=] (int d, float v) { deck (d).setCensor (pressed (v)); },
         [=] (int d) { return deck (d).isCensor(); });

    add ({ "brake", "Brake (freno de plato)", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).brakeStop(); },
         [=] (int d) { return deck (d).isBraking(); });

    add ({ "slip_mode", "Slip", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setSlip (! deck (d).isSlip()); },
         [=] (int d) { return deck (d).isSlip(); });

    // Stems (the separation starts if it had not; with no model the press does nothing).
    for (auto [id, label, part] : { std::tuple { "stem_vocals", "Stems: voz (encender / apagar)", 0 },
                                    std::tuple { "stem_drums", "Stems: batería (encender / apagar)", 1 },
                                    std::tuple { "stem_bass", "Stems: bajo (encender / apagar)", 2 },
                                    std::tuple { "stem_melody", "Stems: melodía (encender / apagar)", 3 } })
    {
        add ({ id, juce::String::fromUTF8 (label), "Stems", T::button },
             [=] (int d, float v) { if (pressed (v) && engine.separateStems (d)) deck (d).toggleStemMute (part); },
             [=] (int d) { return deck (d).getStems() != nullptr && ! deck (d).isStemMuted (part); });
        add ({ juce::String (id) + "_level", juce::String::fromUTF8 (label).upToFirstOccurrenceOf (" (", false, false) + ": nivel", "Stems", T::absolute },
             [=] (int d, float v) { engine.separateStems (d); deck (d).setStemLevel (part, v); });
    }
    add ({ "stem_acapella", "Stems: acapella (solo la voz)", "Stems", T::button },
         [=] (int d, float v) { if (pressed (v) && engine.separateStems (d)) deck (d).soloStem (Deck::stemVocals); });
    add ({ "stem_instrumental", "Stems: instrumental (todo menos la voz)", "Stems", T::button },
         [=] (int d, float v)
         {
             if (! pressed (v) || ! engine.separateStems (d)) return;
             auto& k = deck (d);
             const bool on = k.isStemMuted (Deck::stemVocals) && ! k.isStemMuted (Deck::stemDrums);
             k.resetStems();
             if (! on) k.setStemMute (Deck::stemVocals, true);
         },
         [=] (int d) { return deck (d).isStemMuted (Deck::stemVocals); });
    add ({ "eq_stems", "Ecualizador de stems (graves: bombo y bajo · medios: voz ↔ melodía · agudos: hi-hats)"_u, "Stems", T::button, false },
         [=] (int, float v) { if (pressed (v)) engine.setStemEq (! engine.stemEq.load()); },
         [=] (int) { return engine.stemEq.load(); });
    add ({ "stem_reset", "Stems: todo encendido", "Stems", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).resetStems(); });

    add ({ "key_lock", "Key lock (master tempo)", "Tonalidad", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setKeyLock (! deck (d).isKeyLock()); },
         [=] (int d) { return deck (d).isKeyLock(); });
    add ({ "key_up", "Subir un semitono", "Tonalidad", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setKeyShift (deck (d).getKeyShift() + 1); },
         [=] (int d) { return deck (d).getKeyShift() > 0; });
    add ({ "key_down", "Bajar un semitono", "Tonalidad", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setKeyShift (deck (d).getKeyShift() - 1); },
         [=] (int d) { return deck (d).getKeyShift() < 0; });
    add ({ "key_reset", "Tonalidad original", "Tonalidad", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setKeyShift (0); });
    add ({ "key_match", "Igualar tonalidad con el otro deck", "Tonalidad", T::button },
         [this, deck] (int d, float v)
         {
             if (v < 0.5f) return;
             const int o = engine.otherDeck (d);
             auto mine = deck (d).getTrack(), other = deck (o).getTrack();
             if (mine == nullptr || other == nullptr) return;
             deck (d).setKeyShift (Analysis::semitonesToMatch (mine->meta.key, deck (o).getEffectiveKey()));
         });

    add ({ "quantize", "Quantize", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setQuantize (! deck (d).isQuantizeOn()); },
         [=] (int d) { return deck (d).isQuantizeOn(); });

    add ({ "load", "Cargar pista seleccionada", "Biblioteca", T::button },
         [this] (int d, float v) { if (v > 0.5f && hooks.loadSelected) hooks.loadSelected (d); },
         [=] (int d) { return deck (d).hasTrack(); });

    // Jog / pitch ------------------------------------------------------------
    add ({ "jog", "Jog wheel", "Jog y pitch", T::relative },
         [this, deck] (int d, float revs)
         {
             auto& k = deck (d);
             const double seconds = (double) revs * 1.8;   // 33⅓ rpm platter
             if (k.isScratching())
             {
                 // How fast the platter turns (for a backspin let go while it spins).
                 const double now = juce::Time::getMillisecondCounterHiRes();
                 const double dt = juce::jlimit (1.0, 100.0, now - lastTurnMs[(size_t) d]) / 1000.0;
                 turnSpeed[(size_t) d] = now - lastTurnMs[(size_t) d] > 100.0 ? seconds / dt : turnSpeed[(size_t) d] * 0.7 + (seconds / dt) * 0.3;
                 lastTurnMs[(size_t) d] = now;
                 k.scratchMove (seconds);
             }
             else if (k.isPlaying())
             {
                 // Nudge by how fast the platter turns, not by the size of each message: controllers that send
                 // many small messages (Denon: 894 per turn) and few big ones bend the same.
                 const auto i = (size_t) d;
                 const double now = juce::Time::getMillisecondCounterHiRes();
                 const double gap = now - lastBendMs[i];
                 const double rps = (double) revs / (juce::jlimit (2.0, 60.0, gap) / 1000.0);
                 bendSpeed[i] = gap > 60.0 ? rps : bendSpeed[i] * 0.6 + rps * 0.4;
                 lastBendMs[i] = now;
                 k.jogBend (juce::jlimit (-1.0, 1.0, bendSpeed[i] * 0.35));   // one turn a second ≈ 35 % faster
                 lastJogMs[i] = now;
             }
             else                     k.jogScrub (seconds);
         });

    add ({ "jog_touch", "Jog touch (scratch)", "Jog y pitch", T::button },
         [this, deck] (int d, float v)
         {
             auto& k = deck (d);
             const auto i = (size_t) d;
             if (v > 0.5f) { spinOut[i] = false; if (k.isVinylMode()) k.setScratching (true); return; }
             // Let go while the platter still spins (a backspin, a throw): keep following it until it stops.
             const bool spinning = k.isScratching() && juce::Time::getMillisecondCounterHiRes() - lastTurnMs[i] < 40.0
                                && std::abs (turnSpeed[i]) > 1.5;
             if (spinning) spinOut[i] = true;
             else k.setScratching (false);
         },
         [=] (int d) { return deck (d).isScratching(); });

    add ({ "vinyl_mode", "Modo vinilo / CD", "Jog y pitch", T::button },
         [deck] (int d, float v) { if (v > 0.5f) deck (d).setVinylMode (! deck (d).isVinylMode()); },
         [deck] (int d) { return deck (d).isVinylMode(); });

    add ({ "pitch", "Pitch fader", "Jog y pitch", T::absolute },
         // Club player convention, same as the on-screen fader: up = slower (−), down = faster (+). Controllers send
         // their lowest value at the top of the fader (the − end) and the highest at the bottom (the + end).
         [=] (int d, float v) { auto& k = deck (d); k.pitchFader ((v * 2.0 - 1.0) * k.getPitchRange()); },
         {},
         [=] (int d) { auto& k = deck (d); return (float) juce::jlimit (0.0, 1.0, (1.0 + k.getPitch() / k.getPitchRange()) * 0.5); });

    add ({ "pitch_bend_minus", "Pitch bend −"_u, "Jog y pitch", T::button },
         [=] (int d, float v) { deck (d).jogBend (pressed (v) ? -0.35 : 0.0); });
    add ({ "pitch_bend_plus", "Pitch bend +", "Jog y pitch", T::button },
         [=] (int d, float v) { deck (d).jogBend (pressed (v) ? 0.35 : 0.0); });
    add ({ "pitch_reset", "Pitch a 0 % (suave; dos veces: de una)", "Jog y pitch", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).pitchResetPressed(); },
         [=] (int d) { return deck (d).isPitchGliding(); });
    add ({ "pitch_minus", "Pitch −0.1 %"_u, "Jog y pitch", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setPitch (deck (d).getPitch() - 0.001); });
    add ({ "pitch_plus", "Pitch +0.1 %", "Jog y pitch", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setPitch (deck (d).getPitch() + 0.001); });
    add ({ "all_pitch_minus", "Pitch −0.1 % en ambos decks"_u, "Jog y pitch", T::button, false },
         [=] (int, float v) { if (pressed (v)) for (int k = 0; k < AudioEngine::numDecks; ++k) deck (k).setPitch (deck (k).getPitch() - 0.001); });
    add ({ "all_pitch_plus", "Pitch +0.1 % en ambos decks", "Jog y pitch", T::button, false },
         [=] (int, float v) { if (pressed (v)) for (int k = 0; k < AudioEngine::numDecks; ++k) deck (k).setPitch (deck (k).getPitch() + 0.001); });
    add ({ "pitch_range", "Cambiar rango de pitch", "Jog y pitch", T::button },
         [=] (int d, float v)
         {
             if (! pressed (v)) return;
             const double ranges[] = { 0.06, 0.08, 0.16, 0.5, 1.0 };
             auto& k = deck (d);
             double next = ranges[0];
             for (auto r : ranges) if (k.getPitchRange() < r - 1e-6) { next = r; break; }
             k.setPitchRange (next);
         });

    // Cues & loops -----------------------------------------------------------
    for (int i = 0; i < 8; ++i)
    {
        const auto n = juce::String (i + 1);
        add ({ "hot_cue_" + n, "Hot cue " + n, "Hot cues", T::button },
             [=] (int d, float v) { if (pressed (v)) deck (d).hotCue (i); else deck (d).hotCueRelease (i); },
             [=] (int d) { return deck (d).getHotCue (i) >= 0.0; });
        add ({ "delete_hot_cue_" + n, "Borrar hot cue " + n, "Hot cues", T::button },
             [=] (int d, float v) { if (pressed (v)) deck (d).clearHotCue (i); });
        add ({ "saved_loop_" + n, "Loop guardado " + n, "Loops", T::button },
             [=] (int d, float v) { if (pressed (v)) deck (d).triggerSavedLoop (i); },
             [=] (int d) { auto [a, b] = deck (d).getSavedLoop (i); return b > a; });
    }

    add ({ "loop", "Auto loop on/off", "Loops", T::button },
         [=] (int d, float v)
         {
             if (! pressed (v)) return;
             auto& k = deck (d);
             if (k.isLoopActive()) k.exitLoop(); else k.setAutoLoop (k.getAutoLoopSize());
         },
         [=] (int d) { return deck (d).isLoopActive(); });

    add ({ "loop_half", "Loop ½"_u, "Loops", T::button },
         [=] (int d, float v)
         {
             if (! pressed (v)) return;
             auto& k = deck (d);
             if (k.isLoopActive()) k.scaleLoop (0.5); else k.setAutoLoopSize (juce::jmax (1.0 / 32.0, k.getAutoLoopSize() * 0.5));
         });
    add ({ "loop_double", "Loop ×2"_u, "Loops", T::button },
         [=] (int d, float v)
         {
             if (! pressed (v)) return;
             auto& k = deck (d);
             if (k.isLoopActive()) k.scaleLoop (2.0); else k.setAutoLoopSize (juce::jmin (32.0, k.getAutoLoopSize() * 2.0));
         });
    add ({ "loop_in", "Loop in", "Loops", T::button }, [=] (int d, float v) { if (pressed (v)) deck (d).loopIn(); });
    add ({ "loop_out", "Loop out", "Loops", T::button }, [=] (int d, float v) { if (pressed (v)) deck (d).loopOut(); });
    add ({ "loop_exit", "Salir del loop", "Loops", T::button }, [=] (int d, float v) { if (pressed (v)) deck (d).exitLoop(); });
    add ({ "reloop", "Reloop", "Loops", T::button }, [=] (int d, float v) { if (pressed (v)) deck (d).reloop(); });
    add ({ "loop_move_back", "Mover loop atrás"_u, "Loops", T::button }, [=] (int d, float v) { if (pressed (v)) deck (d).loopMove (-deck (d).getLoopBeats()); });
    add ({ "loop_move_fwd", "Mover loop adelante", "Loops", T::button }, [=] (int d, float v) { if (pressed (v)) deck (d).loopMove (deck (d).getLoopBeats()); });
    add ({ "beatjump_back", "Beatjump atrás"_u, "Loops", T::button }, [=] (int d, float v) { if (pressed (v)) deck (d).beatJump (-deck (d).getAutoLoopSize()); });
    add ({ "beatjump_fwd", "Beatjump adelante", "Loops", T::button }, [=] (int d, float v) { if (pressed (v)) deck (d).beatJump (deck (d).getAutoLoopSize()); });

    for (int i = 0; i < 4; ++i)
    {
        const double size = rollSizes[i];
        const auto label = size < 1.0 ? "1/" + juce::String ((int) std::round (1.0 / size)) : juce::String ("1");
        add ({ "loop_roll_" + juce::String (i + 1), "Loop roll " + label, "Loops", T::button },
             [=] (int d, float v) { deck (d).loopRoll (size, pressed (v)); },
             [=] (int d) { return deck (d).isRolling() && std::abs (deck (d).getRollBeats() - size) < 1e-9; });
    }

    // Mixer ------------------------------------------------------------------
    auto absParam = [this] (const juce::String& id, const juce::String& label, auto getAtomic, float lo, float hi)
    {
        add ({ id, label, "Mixer", ControlType::absolute },
             [getAtomic, lo, hi] (int d, float v) { getAtomic (d) = juce::jmap (v, lo, hi); },
             {},
             [getAtomic, lo, hi] (int d) { return juce::jlimit (0.0f, 1.0f, (getAtomic (d).load() - lo) / (hi - lo)); });
    };
    absParam ("gain",     "Ganancia",  [this] (int d) -> std::atomic<float>& { return engine.channel (d).trimDb; }, -12.0f, 12.0f);
    absParam ("eq_high",  "EQ agudos", [this] (int d) -> std::atomic<float>& { return engine.channel (d).eqHigh; }, 0.0f, 1.0f);
    absParam ("eq_mid",   "EQ medios", [this] (int d) -> std::atomic<float>& { return engine.channel (d).eqMid; }, 0.0f, 1.0f);
    absParam ("eq_low",   "EQ graves", [this] (int d) -> std::atomic<float>& { return engine.channel (d).eqLow; }, 0.0f, 1.0f);
    absParam ("filter",   "Filtro",    [this] (int d) -> std::atomic<float>& { return engine.channel (d).filter; }, -1.0f, 1.0f);
    absParam ("volume",   "Volumen de canal", [this] (int d) -> std::atomic<float>& { return engine.channel (d).fader; }, 0.0f, 1.0f);

    // Pads in the deck's current page (PAD 1–8 / PAD PAGE)
    for (int i = 0; i < 8; ++i)
    {
        add ({ "pad_" + juce::String (i + 1), "Pad " + juce::String (i + 1) + " (página actual)"_u, "Pads", T::button },
             [this, i] (int d, float v) { if (hooks.padPress) hooks.padPress (d, i, v, false); },
             [this, i] (int d) { return hooks.padLed && hooks.padLed (d, i) >= (int) Led::on; });
        add ({ "pad_shift_" + juce::String (i + 1), "SHIFT + Pad " + juce::String (i + 1), "Pads", T::button },
             [this, i] (int d, float v) { if (hooks.padPress) hooks.padPress (d, i, v, true); });
    }
    for (int i = 0; i < Sampler::numSlots; ++i)
    {
        const auto number = juce::String (i + 1);
        add ({ "sample_play_" + number, "Disparar sample " + number, "Pads", T::button },
             [this, i] (int d, float v) { if (v > 0.0f) engine.sampler().trigger (i, d, 1.0f); },
             [this, i] (int) { return engine.sampler().playing (i); });
        add ({ "sample_stop_" + number, "Detener sample " + number, "Pads", T::button },
             [this, i] (int, float v) { if (v > 0.0f) engine.sampler().stop (i); });
    }
    // Pad-mode buttons of controllers (HOT CUE, LOOP, ROLL…): the screen shows the same page.
    for (auto [id, label, page, note] : { std::tuple { "pad_mode_hot_cue", "Modo de pads: HOT CUE", 0, "" },
                                          std::tuple { "pad_mode_roll", "Modo de pads: ROLL", 1, "" },
                                          std::tuple { "pad_mode_loop", "Modo de pads: LOOP", 2, "" },
                                          std::tuple { "pad_mode_saved_loop", "Modo de pads: LOOPS GUARDADOS (SLICER)", 3, "SLICER: los pads disparan los loops guardados" },
                                          std::tuple { "pad_mode_jump", "Modo de pads: BEAT JUMP", 4, "" },
                                          std::tuple { "pad_mode_cue_loop", "Modo de pads: CUE LOOP", 5, "" },
                                          std::tuple { "pad_mode_slicer", "Modo de pads: SLICER", 6, "" },
                                          std::tuple { "pad_mode_slicer_loop", "Modo de pads: SLICER LOOP", 7, "" },
                                          std::tuple { "pad_mode_key", "Modo de pads: TONO (TONE PLAY)", -1, "TONO: los pads suben y bajan la tonalidad" },
                                          std::tuple { "pad_mode_fx", "Modo de pads: FX", -1, "FX: pads 1-3 = efectos del deck · 4 reverse · 5 censor · 6 brake · 7 backspin" },
                                          std::tuple { "pad_mode_sampler", "Modo de pads: SAMPLER", 8, "" },
                                          std::tuple { "pad_mode_velocity_sampler", "Modo de pads: VELOCITY SAMPLER", 9, "" },
                                          std::tuple { "pad_mode_stems", "Modo de pads: STEMS", 10, "" },
                                          std::tuple { "pad_mode_video", "Modo de pads: VIDEO (clips)", 11, "" } })
        add ({ id, juce::String::fromUTF8 (label), "Pads", T::button },
             [this, page, note = juce::String::fromUTF8 (note)] (int d, float v) { if (v > 0.5f && hooks.padMode) hooks.padMode (d, page, note); },
             [this, page] (int d) { return page >= 0 && hooks.isPadPage && hooks.isPadPage (d, page); });

    add ({ "pad_page", "Página de pads siguiente"_u, "Pads", T::button },
         [this] (int d, float v) { if (v > 0.5f && hooks.padPage) hooks.padPage (d); });

    add ({ "switch_pfl", "Cambiar pre-escucha (PFL) de deck", "Mixer", T::button, false },
         [this] (int, float v)
         {
             if (v < 0.5f) return;
             const int a = engine.visibleDeck (0), b = engine.visibleDeck (1);
             const bool toB = engine.channel (a).pfl.load() && ! engine.channel (b).pfl.load();
             engine.channel (a).pfl = ! toB;
             engine.channel (b).pfl = toB;
         });
    add ({ "crossfader_left", "Crossfader a la izquierda", "Mixer", T::button, false },
         [this] (int, float v) { if (v > 0.5f) engine.moveCrossfader (engine.crossfaderHandle() - 0.1f); });
    add ({ "crossfader_right", "Crossfader a la derecha", "Mixer", T::button, false },
         [this] (int, float v) { if (v > 0.5f) engine.moveCrossfader (engine.crossfaderHandle() + 0.1f); });
    add ({ "mix_now", "Mezclar ahora (entra el otro deck en sync y cruza en 8 beats)", "Mixer", T::button, false },
         [this] (int, float v)
         {
             if (v < 0.5f) return;
             const int a = engine.visibleDeck (0), b = engine.visibleDeck (1);   // the two decks on screen
             const bool p0 = engine.deck (a).isPlaying(), p1 = engine.deck (b).isPlaying();
             if (p0 == p1) return;                                    // needs exactly one deck on air
             const int out = p0 ? a : b, in = p0 ? b : a;
             auto& next = engine.deck (in);
             if (next.getTrack() == nullptr) return;
             next.setSync (true);
             next.setPlaying (true);
             const double bpm = engine.deck (out).getEffectiveBpm();
             engine.startAutoCrossfade (in % 2 == 0 ? -1.0f : 1.0f, bpm > 1.0 ? 8.0 * 60.0 / bpm : 6.0);
         });
    add ({ "emergency_play", "Play de emergencia (si no suena nada)", "Transporte", T::button, false },
         [this] (int, float v)
         {
             if (v < 0.5f) return;
             for (int k = 0; k < AudioEngine::numDecks; ++k) if (engine.deck (k).isPlaying()) return;
             int d = engine.visibleDeck (engine.crossfader.load() > 0.0f ? 1 : 0);
             if (engine.deck (d).getTrack() == nullptr) d = engine.otherDeck (d);
             if (engine.deck (d).getTrack() != nullptr) engine.deck (d).setPlaying (true);
         });

    add ({ "pfl", "Pre-escucha (PFL)", "Mixer", T::button },
         [this] (int d, float v) { if (v > 0.5f) engine.channel (d).pfl = ! engine.channel (d).pfl.load(); },
         [this] (int d) { return engine.channel (d).pfl.load(); });

    // Deck effects (controllers with an FX unit on each side): 3 per deck. A unit bound to deck 1 or 2 is that side's
    // unit and works on the deck shown there (1 / 3, 2 / 4), as the screen's effect panels do.
    auto fxDeck = [this] (int d) { return d < 2 ? engine.visibleDeck (d) : d; };
    for (int u = 0; u < AudioEngine::numDeckFx; ++u)
    {
        const auto n = juce::String (u + 1);
        add ({ "effect_active_" + n, "FX " + n + " del deck on/off", "Efectos", T::button },
             [this, u, fxDeck] (int d, float v) { if (v > 0.5f) engine.deckFx (fxDeck (d), u).enabled = ! engine.deckFx (fxDeck (d), u).enabled.load(); },
             [this, u, fxDeck] (int d) { return engine.deckFx (fxDeck (d), u).enabled.load(); });
        add ({ "effect_wet_" + n, "FX " + n + " del deck: nivel", "Efectos", T::absolute },
             [this, u, fxDeck] (int d, float v) { engine.deckFx (fxDeck (d), u).wet = v; }, {},
             [this, u, fxDeck] (int d) { return engine.deckFx (fxDeck (d), u).wet.load(); });
        add ({ "effect_param_" + n, "FX " + n + " del deck: beats", "Efectos", T::absolute },
             [this, u, fxDeck] (int d, float v) { engine.deckFx (fxDeck (d), u).param = v; }, {},
             [this, u, fxDeck] (int d) { return engine.deckFx (fxDeck (d), u).param.load(); });
        add ({ "effect_select_" + n, "FX " + n + " del deck: siguiente efecto", "Efectos", T::button },
             [this, u, fxDeck] (int d, float v)
             {
                 if (v < 0.5f) return;
                 auto& f = engine.deckFx (fxDeck (d), u);
                 f.enabled = false;
                 const auto next = (BeatFx::Type) ((f.type.load() + 1) % (int) BeatFx::Type::numTypes);
                 f.type = (int) next;
                 f.param = BeatFx::defaultParam (next);
                 f.wet = BeatFx::defaultLevel (next);
             });
    }
    for (auto [id, label, dir] : { std::tuple { "effect_beat_down", "FX del deck: BEAT ◀", -1 }, std::tuple { "effect_beat_up", "FX del deck: BEAT ▶", +1 } })
        add ({ id, juce::String::fromUTF8 (label), "Efectos", T::button },
             [this, dir] (int d, float v)
             {
                 if (v < 0.5f) return;
                 for (int u = 0; u < AudioEngine::numDeckFx; ++u)
                 {
                     auto& f = engine.deckFx (d, u);
                     f.param = BeatFx::stepBeat ((BeatFx::Type) f.type.load(), f.param.load(), dir);
                 }
             });

    // BEAT FX of the mixer (controllers with a single effect section, club mixer style).
    using BX = AudioEngine::BeatFxSection;
    add ({ "beat_fx_on", "BEAT FX ON/OFF", "Efectos", T::button, false },
         [this] (int, float v) { if (v > 0.5f) engine.beatFx().on = ! engine.beatFx().on.load(); },
         [this] (int) { return engine.beatFx().on.load(); });
    add ({ "beat_fx_level", "BEAT FX LEVEL/DEPTH", "Efectos", T::absolute, false },
         [this] (int, float v) { engine.beatFx().level = v; }, {},
         [this] (int) { return engine.beatFx().level.load(); });
    add ({ "beat_fx_select", "BEAT FX: siguiente efecto", "Efectos", T::button, false },
         [this] (int, float v)
         {
             if (v < 0.5f) return;
             auto& b = engine.beatFx();
             b.select (BeatFx::clubStep ((BeatFx::Type) b.type.load(), +1));
         });
    add ({ "beat_fx_select_back", "BEAT FX: efecto anterior", "Efectos", T::button, false },
         [this] (int, float v)
         {
             if (v < 0.5f) return;
             auto& b = engine.beatFx();
             b.select (BeatFx::clubStep ((BeatFx::Type) b.type.load(), -1));
         });
    add ({ "beat_fx_tap", "BEAT FX: TAP (marcar el BPM)", "Efectos", T::button, false },
         [this] (int, float v) { if (v > 0.5f) engine.beatFx().tap(); });
    add ({ "beat_fx_auto", "BEAT FX: AUTO (BPM del tema)", "Efectos", T::button, false },
         [this] (int, float v) { if (v > 0.5f) engine.beatFx().tapBpm = 0.0f; },
         [this] (int) { return engine.beatFx().tapBpm.load() <= 0.0f; });
    add ({ "beat_fx_time", "BEAT FX: TIME", "Efectos", T::absolute, false },
         [this] (int, float v) { engine.beatFx().timeMs = v < 0.02f ? 0.0f : (float) (10.0 * std::pow (1600.0, (double) v)); });
    add ({ "beat_fx_beat_down", "BEAT FX: BEAT ◀"_u, "Efectos", T::button, false },
         [this] (int, float v) { if (v > 0.5f) engine.beatFx().stepBeat (-1); });
    add ({ "beat_fx_beat_up", "BEAT FX: BEAT ▶"_u, "Efectos", T::button, false },
         [this] (int, float v) { if (v > 0.5f) engine.beatFx().stepBeat (+1); });
    add ({ "beat_fx_channel_next", "BEAT FX: siguiente canal (CH SELECT)", "Efectos", T::button, false },
         [this] (int, float v) { if (v > 0.5f) { auto& b = engine.beatFx(); b.target = (b.target.load() + 1) % BX::numTargets; } });
    // The BEAT FX used from a deck's own controls (a 2-deck controller with an FX button and knob on
    // each side): ON sends the effect to that deck's channel; its knob moves the level only while the
    // effect is on that deck, so the two knobs never fight over it.
    add ({ "beat_fx_on_deck", "BEAT FX en este deck: on/off", "Efectos", T::button },
         [this] (int d, float v)
         {
             if (v < 0.5f) return;
             auto& b = engine.beatFx();
             const int side = d % 2;
             if (b.on.load() && b.target.load() == side) b.on = false;
             else { b.target = side; b.on = true; }
         },
         [this] (int d) { return engine.beatFx().on.load() && engine.beatFx().target.load() == d % 2; });
    add ({ "beat_fx_level_deck", "BEAT FX en este deck: nivel", "Efectos", T::absolute },
         [this] (int d, float v) { if (engine.beatFx().target.load() == d % 2) engine.beatFx().level = v; }, {},
         [this] (int d) { return engine.beatFx().target.load() == d % 2 ? engine.beatFx().level.load() : -1.0f; });
    add ({ "beat_fx_channel", "BEAT FX: canal de este deck (CH SELECT)", "Efectos", T::button },
         [this] (int d, float v) { if (v > 0.5f) engine.beatFx().target = d % 2; });   // CH 1 / CH 2 = its side
    add ({ "beat_fx_master", "BEAT FX: MASTER (CH SELECT)", "Efectos", T::button, false },
         [this] (int, float v) { if (v > 0.5f) engine.beatFx().target = BX::master; });
    add ({ "color_fx_next", "SOUND COLOR FX: siguiente", "Efectos", T::button, false },
         [this] (int, float v)
         {
             if (v < 0.5f) return;
             const int next = engine.channel (0).colorOn.load() ? (engine.channel (0).colorType.load() + 1) % (int) ChannelStrip::Color::numColors : 0;
             for (int c = 0; c < AudioEngine::numDecks; ++c) { engine.channel (c).colorType = next; engine.channel (c).colorOn = true; }
         });
    // Decks 3 and 4 ------------------------------------------------------------
    add ({ "deck_swap", "Cambiar de deck en este lado (1 ⇄ 3, 2 ⇄ 4)"_u, "Decks", T::button },
         [this] (int d, float v) { if (v > 0.5f) engine.swapSide (d % 2); },
         [this] (int d) { return engine.visibleDeck (d % 2) >= 2; });
    for (int k = 0; k < AudioEngine::numDecks; ++k)
        add ({ "deck_select_" + juce::String (k + 1), "Mostrar el deck " + juce::String (k + 1) + " en su lado", "Decks", T::button, false },
             [this, k] (int, float v) { if (v > 0.5f) engine.showDeck (k); },
             [this, k] (int) { return engine.isVisible (k); });

    add ({ "instant_doubles", "Instant doubles (copiar el otro deck)", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).cloneFrom (deck (engine.otherDeck (d))); });
    add ({ "master", "Deck maestro", "Transporte", T::button },
         [this] (int d, float v) { if (v > 0.5f) engine.masterDeck = engine.masterDeck.load() == d ? -1 : d; },
         [this] (int d) { return engine.masterDeck.load() == d; });

    add ({ "backspin", "Backspin", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).backspinStop(); },
         [=] (int d) { return deck (d).isBackspinning(); });

    auto globalAbs = [this] (const juce::String& id, const juce::String& label, std::atomic<float>& a, float lo, float hi)
    {
        add ({ id, label, "Mixer", ControlType::absolute, false },
             [&a, lo, hi] (int, float v) { a = juce::jmap (v, lo, hi); },
             {},
             [&a, lo, hi] (int) { return juce::jlimit (0.0f, 1.0f, (a.load() - lo) / (hi - lo)); });
    };
    add ({ "crossfader", "Crossfader", "Mixer", ControlType::absolute, false },
         [this] (int, float v) { engine.moveCrossfader (juce::jmap (v, -1.0f, 1.0f)); },
         {},
         [this] (int) { return juce::jlimit (0.0f, 1.0f, (engine.crossfaderHandle() + 1.0f) * 0.5f); });
    globalAbs ("master_volume",     "Volumen master",        engine.masterDb, -40.0f, 6.0f);
    globalAbs ("headphone_mix",     "Mezcla auriculares",    engine.cueMix, 0.0f, 1.0f);
    globalAbs ("headphone_volume",  "Volumen auriculares",   engine.phonesDb, -40.0f, 6.0f);

    // Browser & global -------------------------------------------------------
    add ({ "browser_scroll", "Navegar biblioteca", "Biblioteca", T::relative, false },
         [this] (int, float v) { if (hooks.browse && std::abs (v) > 0.0f) hooks.browse (v > 0 ? juce::jmax (1, (int) v) : juce::jmin (-1, (int) v)); });

    // SOUND COLOR FX chosen by a button (controllers with FX buttons for the filter knob: Hercules FX 1–4).
    // Pressing the one that is on goes back to the plain filter.
    for (auto [id, label, type] : { std::tuple { "color_fx_filter", "Perilla de filtro: FILTER", ChannelStrip::Color::filter },
                                    std::tuple { "color_fx_space", "Perilla de filtro: SPACE", ChannelStrip::Color::space },
                                    std::tuple { "color_fx_echo", "Perilla de filtro: DUB ECHO", ChannelStrip::Color::dubEcho },
                                    std::tuple { "color_fx_sweep", "Perilla de filtro: SWEEP", ChannelStrip::Color::sweep },
                                    std::tuple { "color_fx_noise", "Perilla de filtro: NOISE", ChannelStrip::Color::noise },
                                    std::tuple { "color_fx_crush", "Perilla de filtro: CRUSH", ChannelStrip::Color::crush } })
        add ({ id, label, "Efectos", T::button, false },
             [this, type] (int, float v)
             {
                 if (v < 0.5f) return;
                 const bool already = engine.channel (0).colorOn.load() && engine.channel (0).colorType.load() == (int) type;
                 for (int c = 0; c < AudioEngine::numDecks; ++c)
                 {
                     engine.channel (c).colorType = (int) (already ? ChannelStrip::Color::filter : type);
                     engine.channel (c).colorOn = true;
                 }
             },
             [this, type] (int) { return engine.channel (0).colorOn.load() && engine.channel (0).colorType.load() == (int) type; });

    add ({ "unload", "Expulsar el tema del deck", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v) && ! deck (d).isPlaying()) deck (d).setTrack (nullptr); });

    add ({ "browser_show_folders", "Biblioteca: ir a las playlists / carpetas", "Biblioteca", T::button, false },
         [this] (int, float v) { if (v > 0.5f && hooks.browseFolders) hooks.browseFolders (true); },
         [this] (int) { return hooks.browsingFolders && hooks.browsingFolders(); });
    add ({ "browser_show_songs", "Biblioteca: ir a los temas", "Biblioteca", T::button, false },
         [this] (int, float v) { if (v > 0.5f && hooks.browseFolders) hooks.browseFolders (false); },
         [this] (int) { return ! (hooks.browsingFolders && hooks.browsingFolders()); });

    add ({ "browser_focus", "Biblioteca: pasar de los temas a las playlists (y volver)", "Biblioteca", T::button, false },
         [this] (int, float v) { if (v > 0.5f && hooks.browseFocus) hooks.browseFocus(); });
    // The browse knob pushed, as in VirtualDJ: on the folders it goes in (a folder opens / closes, a playlist
    // shows its songs); on the songs it loads the selected one on this deck.
    add ({ "load_or_enter", "Perilla del buscador apretada: entrar a la carpeta / playlist, o cargar el tema", "Biblioteca", T::button },
         [this] (int d, float v)
         {
             if (v < 0.5f) return;
             if (hooks.browsingFolders && hooks.browsingFolders()) { if (hooks.browseFocus) hooks.browseFocus(); }
             else if (hooks.loadSelected) hooks.loadSelected (d);
         });
    // BACK: from the songs to the folders; on the folders it opens / closes the folder it stands on.
    add ({ "browser_back", "BACK: volver a las carpetas / abrir o cerrar la carpeta", "Biblioteca", T::button, false },
         [this] (int, float v)
         {
             if (v < 0.5f) return;
             if (hooks.browsingFolders && hooks.browsingFolders()) { if (hooks.toggleFolder) hooks.toggleFolder(); }
             else if (hooks.browseFolders) hooks.browseFolders (true);
         },
         [this] (int) { return hooks.browsingFolders && hooks.browsingFolders(); });

    add ({ "record", "Grabar", "Global", T::button, false },
         [this] (int, float v) { if (v > 0.5f && hooks.toggleRecord) hooks.toggleRecord(); },
         [this] (int) { return engine.recorder().isRecording(); });

    add ({ "shift", "Shift", "Global", T::button, false }, [] (int, float) {});
    add ({ "automix", "AUTOMIX iniciar / detener", "Global", T::button, false },
         [this] (int, float v) { if (v > 0.5f && hooks.toggleAutoMix) hooks.toggleAutoMix(); });

    // Pads of a fixed page ---------------------------------------------------
    // Controllers whose pads send another message in each pad mode (Hercules, Pioneer…) map every
    // mode to these, whatever page the screen shows. Same sizes and layout as the screen's pages.
    for (int i = 0; i < 8; ++i)
    {
        const auto n = juce::String (i + 1);
        const double loopSize = padLoopSizes[i], rollSize = padRollSizes[i];
        const double jump = (i < 4 ? -1.0 : 1.0) * padJumpSizes[i % 4];
        add ({ "pad_loop_" + n, "Pad LOOP " + n + " (" + juce::String (loopSize) + " beats)", "Pads", T::button },
             [=] (int d, float v)
             {
                 if (! pressed (v)) return;
                 auto& k = deck (d);
                 if (k.isLoopActive() && ! k.isRolling() && std::abs (k.getLoopBeats() - loopSize) < 0.01) k.exitLoop();
                 else k.setAutoLoop (loopSize);
             });
        setLevel ("pad_loop_" + n, [=] (int d)
        {
            auto& k = deck (d);
            if (! k.hasTrack()) return Led::off;
            return k.isLoopActive() && ! k.isRolling() && std::abs (k.getLoopBeats() - loopSize) < 0.01 ? Led::on : Led::dim;
        });
        add ({ "pad_roll_" + n, "Pad ROLL " + n + " (" + juce::String (rollSize) + " beats)", "Pads", T::button },
             [=] (int d, float v) { deck (d).loopRoll (rollSize, pressed (v)); });
        setLevel ("pad_roll_" + n, [=] (int d)
        {
            auto& k = deck (d);
            if (! k.hasTrack()) return Led::off;
            return k.isRolling() && std::abs (k.getRollBeats() - rollSize) < 1e-9 ? Led::on : Led::dim;
        });
        add ({ "pad_jump_" + n, "Pad JUMP " + n + " (" + juce::String (jump) + " beats)", "Pads", T::button },
             [=] (int d, float v) { if (pressed (v)) deck (d).beatJump (jump); });
        add ({ "pad_jump_long_" + n, "Pad JUMP " + n + " con SHIFT (" + juce::String (jump * 4.0) + " beats)", "Pads", T::button },
             [=] (int d, float v) { if (pressed (v)) deck (d).beatJump (jump * 4.0); });
        for (auto* id : { "pad_jump_", "pad_jump_long_" })
            setLevel (id + n, [=] (int d) { return deck (d).hasTrack() ? Led::dim : Led::off; });
    }

    // More transport / loop / key functions ----------------------------------
    add ({ "stutter", "Stutter (volver al cue y seguir)", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v) && deck (d).hasTrack()) { deck (d).seek (deck (d).getCuePoint()); deck (d).setPlaying (true); } });
    add ({ "start_play", "Ir al principio y reproducir", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v) && deck (d).hasTrack()) { deck (d).seek (0.0); deck (d).setPlaying (true); } });
    add ({ "loop_4", "Loop de 4 beats on/off", "Loops", T::button },
         [=] (int d, float v)
         {
             if (! pressed (v)) return;
             auto& k = deck (d);
             if (k.isLoopActive() && std::abs (k.getLoopBeats() - 4.0) < 0.01) k.exitLoop(); else k.setAutoLoop (4.0);
         },
         [=] (int d) { return deck (d).isLoopActive() && std::abs (deck (d).getLoopBeats() - 4.0) < 0.01; });
    add ({ "loop_resize", "Perilla de loop (½ / ×2)"_u, "Loops", T::relative },
         [=] (int d, float v)
         {
             if (v == 0.0f) return;
             auto& k = deck (d);
             const double f = v > 0.0f ? 2.0 : 0.5;
             if (k.isLoopActive()) k.scaleLoop (f);
             else k.setAutoLoopSize (juce::jlimit (1.0 / 32.0, 32.0, k.getAutoLoopSize() * f));
         });
    add ({ "jog_search", "Jog rápido (buscar en el tema, con SHIFT)"_u, "Jog y pitch", T::relative },
         [=] (int d, float revs)
         {
             auto& k = deck (d);
             if (k.hasTrack()) k.seek (juce::jlimit (0.0, k.getLength(), k.getPosition() + (double) revs * 15.0));
         });
    // Controller functions as VirtualDJ gives them (Denon MCX8000 and others).
    add ({ "goto_start", "Volver al principio del tema (sin arrancar)", "Transporte", T::button },
         [=] (int d, float v) { if (pressed (v) && deck (d).hasTrack()) deck (d).seek (0.0); });
    for (auto [id, label, dir] : { std::tuple { "hot_cue_prev", "Ir al hot cue anterior", -1 }, std::tuple { "hot_cue_next", "Ir al hot cue siguiente", +1 } })
        add ({ id, label, "Hot cues", T::button },
             [=] (int d, float v)
             {
                 if (! pressed (v) || ! deck (d).hasTrack()) return;
                 auto& k = deck (d);
                 const double pos = k.getPosition();
                 double best = -1.0;
                 for (int i = 0; i < 8; ++i)
                 {
                     const double c = k.getHotCue (i);
                     if (c < 0.0) continue;
                     if (dir > 0 ? c > pos + 0.05 && (best < 0.0 || c < best) : c < pos - 0.5 && c > best) best = c;
                 }
                 if (best >= 0.0) k.seek (best);
             });
    // Fader start: the controller says when the channel fader leaves its minimum (SHIFT + fader).
    add ({ "fader_start", "Fader start (subir el fader arranca, bajarlo vuelve al cue)", "Transporte", T::button },
         [=] (int d, float v)
         {
             auto& k = deck (d);
             if (! k.hasTrack()) return;
             if (v > 0.5f) { if (! k.isPlaying()) k.setPlaying (true); }
             else if (k.isPlaying()) { k.setPlaying (false); k.seek (k.getCuePoint()); }
         });
    add ({ "stop_time", "Tiempo de frenado (perilla STOP TIME)", "Transporte", T::absolute },
         [=] (int d, float v) { deck (d).setBrakeTime (0.05 + (double) v * 4.95); },
         {},
         [=] (int d) { return (float) juce::jlimit (0.0, 1.0, (deck (d).getBrakeTime() - 0.05) / 4.95); });
    add ({ "crossfader_curve", "Curva del crossfader (perilla)", "Mixer", T::absolute, false },
         [=] (int, float v) { engine.crossfaderCurve = v < 0.33f ? 0 : v < 0.66f ? 2 : 1; });
    add ({ "effect_beats", "FX del deck: perilla BEATS (girar)", "Efectos", T::relative },
         [=] (int d, float v)
         {
             if (v == 0.0f) return;
             d = d < 2 ? engine.visibleDeck (d) : d;          // the side's unit: the deck shown there
             // The effects that are on; with none on, the ones timed in beats (REVERB's amount and PITCH stay put).
             bool anyOn = false;
             for (int u = 0; u < AudioEngine::numDeckFx; ++u) anyOn = anyOn || engine.deckFx (d, u).enabled.load();
             for (int u = 0; u < AudioEngine::numDeckFx; ++u)
             {
                 auto& f = engine.deckFx (d, u);
                 const auto t = (BeatFx::Type) f.type.load();
                 if (anyOn ? ! f.enabled.load() : (t == BeatFx::Type::reverb || t == BeatFx::Type::pitch)) continue;
                 f.param = BeatFx::stepBeat (t, f.param.load(), v > 0.0f ? 1 : -1);
             }
         });
    for (auto [id, label, dir] : { std::tuple { "waveform_zoom_in", "Zoom de la onda +", +1 }, std::tuple { "waveform_zoom_out", "Zoom de la onda −", -1 } })
        add ({ id, juce::String::fromUTF8 (label), "Biblioteca", T::button, false },
             [=] (int, float v) { if (pressed (v) && hooks.waveformZoom) hooks.waveformZoom (dir); });
    add ({ "automix_queue", "LOAD PREP: agregar el tema seleccionado a la lista de AUTOMIX", "Biblioteca", T::button, false },
         [=] (int, float v) { if (pressed (v) && hooks.queueSelected) hooks.queueSelected(); });

    // NEEDLE DROP strip: touching a point of the strip jumps there. Ignored while the track is heard
    // (playing with its fader up), so a touch by mistake never cuts the mix.
    add ({ "needle_search", "Needle drop (tira táctil: saltar a ese punto del tema)"_u, "Jog y pitch", T::absolute },
         [=] (int d, float v)
         {
             auto& k = deck (d);
             if (k.hasTrack() && ! (k.isPlaying() && engine.channel (d).fader.load() > 0.05f))
                 k.seek ((double) juce::jlimit (0.0f, 1.0f, v) * k.getLength());
         });
    add ({ "key_tone_down", "Bajar un tono (2 semitonos)", "Tonalidad", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setKeyShift (deck (d).getKeyShift() - 2); },
         [=] (int d) { return deck (d).getKeyShift() < 0; });
    add ({ "key_tone_up", "Subir un tono (2 semitonos)", "Tonalidad", T::button },
         [=] (int d, float v) { if (pressed (v)) deck (d).setKeyShift (deck (d).getKeyShift() + 2); },
         [=] (int d) { return deck (d).getKeyShift() > 0; });

    // Controller lights ------------------------------------------------------
    // Beatmatch guide: arrows that say which way to move the tempo / nudge the jog.
    auto guideLight = [this] (const juce::String& id, const juce::String& label, bool phase, Guide want)
    {
        add ({ id, label, "Luces", T::button }, [] (int, float) {},
             [this, phase, want] (int d) { return (phase ? phaseGuide (d) : tempoGuide (d)) == want; });
    };
    guideLight ("guide_tempo_faster", "Guía de tempo: acelerar (luz)"_u, false, Guide::faster);
    guideLight ("guide_tempo_slower", "Guía de tempo: frenar (luz)"_u, false, Guide::slower);
    guideLight ("guide_tempo_ok",     "Guía de tempo: igualado (luz)"_u, false, Guide::ok);
    guideLight ("guide_phase_behind", "Guía de fase: atrasado (luz)"_u, true, Guide::faster);
    guideLight ("guide_phase_ahead",  "Guía de fase: adelantado (luz)"_u, true, Guide::slower);
    guideLight ("guide_phase_ok",     "Guía de fase: en fase (luz)"_u, true, Guide::ok);

    add ({ "vu_meter", "Medidor del canal (luces)", "Luces", T::absolute }, [] (int, float) {});
    add ({ "platter_ring", "Aro de luz del plato (gira como un vinilo)", "Luces", T::absolute }, [] (int, float) {});
    add ({ "vu_master", "Medidor master (luces)", "Luces", T::absolute, false }, [] (int, float) {});
    add ({ "end_warning", "Aviso de fin de tema (luz)", "Luces", T::button }, [] (int, float) {});
    setLevel ("end_warning", [=] (int d)
    {
        auto& k = deck (d);
        return k.isPlaying() && k.hasTrack() && k.getLength() - k.getPosition() < 30.0 ? Led::blink : Led::off;
    });

    // Same states as the screen: PLAY blinks while a loaded deck is paused, CUE blinks when pressing
    // it would set a new cue point, PADs follow the deck's current pad page.
    setLevel ("play_pause", [=] (int d)
    {
        auto& k = deck (d);
        return k.isPlaying() ? Led::on : k.hasTrack() ? Led::blink : Led::off;
    });
    setLevel ("cue_button", [=] (int d)
    {
        auto& k = deck (d);
        if (! k.hasTrack()) return Led::off;
        if (k.isPlaying()) return Led::off;
        return std::abs (k.getPosition() - k.getCuePoint()) < 0.02 ? Led::on : Led::blink;
    });
    for (auto* id : { "loop_in", "loop_out" })            // the loop being played: both ends blink
        setLevel (id, [=] (int d) { return deck (d).isLoopActive() && ! deck (d).isRolling() ? Led::blink : Led::off; });
    for (auto* id : { "loop_exit", "reloop" })
        setLevel (id, [=] (int d) { return deck (d).isLoopActive() ? Led::on : Led::off; });
    for (int i = 0; i < 8; ++i)
        setLevel ("pad_" + juce::String (i + 1), [this, i] (int d)
        {
            return hooks.padLed ? (Led) juce::jlimit (0, 3, hooks.padLed (d, i)) : Led::off;
        });

    // RGB pads: the colours of the screen (hot cues by slot, saved loops in the slot's paler colour,
    // loops / rolls / jumps in the deck's colour).
    for (int i = 0; i < 8; ++i)
    {
        const auto n = juce::String (i + 1);
        setColour ("pad_" + n, [this, i] (int d) { return hooks.padColour ? hooks.padColour (d, i) : Theme::hotCueColour (i); });
        for (auto* id : { "hot_cue_", "delete_hot_cue_" })
            setColour (id + n, [i] (int) { return Theme::hotCueColour (i); });
        // With SHIFT held, pads that send their own message still show which cues there are to delete.
        setLevel ("delete_hot_cue_" + n, [=] (int d) { return deck (d).getHotCue (i) >= 0.0 ? Led::on : Led::off; });
        setColour ("saved_loop_" + n, [i] (int) { return Theme::hotCueColour (i).withMultipliedSaturation (0.6f); });
        for (auto* id : { "pad_loop_", "pad_roll_", "pad_jump_", "pad_jump_long_", "loop_roll_" })
            setColour (id + n, [] (int d) { return Theme::get().deckColour (d); });
    }
    for (auto* id : { "loop", "loop_4", "loop_in", "loop_out", "reloop", "loop_exit", "key_up", "key_down",
                      "key_tone_up", "key_tone_down", "key_reset", "key_match", "pitch_range" })
        setColour (id, [] (int d) { return Theme::get().deckColour (d); });
    for (int u = 0; u < AudioEngine::numDeckFx; ++u)
        for (auto* id : { "effect_active_", "effect_select_" })
            setColour (id + juce::String (u + 1), [] (int) { return Theme::get().accent(); });
    for (auto* id : { "reverse", "censor", "brake", "backspin" })
        setColour (id, [] (int) { return Theme::get().accent(); });
}

} // namespace om
