#include "MidiEngine.h"
#include "../Library/Library.h"
#include "../Common/Strings.h"

namespace om
{

//==============================================================================
static juce::String kindName (MidiBinding::Kind k)
{
    switch (k)
    {
        case MidiBinding::Kind::note:       return "note";
        case MidiBinding::Kind::cc:         return "cc";
        case MidiBinding::Kind::pitchWheel: return "pitchwheel";
    }
    return "note";
}

static juce::String encodingName (MidiBinding::Encoding e)
{
    switch (e)
    {
        case MidiBinding::Encoding::button:         return "button";
        case MidiBinding::Encoding::absolute7:      return "abs7";
        case MidiBinding::Encoding::absolute14:     return "abs14";
        case MidiBinding::Encoding::relativeOffset: return "rel_offset";
        case MidiBinding::Encoding::relativeTwos:   return "rel_twos";
        case MidiBinding::Encoding::relativeSign:   return "rel_sign";
    }
    return "button";
}

juce::var MidiBinding::toVar() const
{
    auto o = std::make_unique<juce::DynamicObject>();
    o->setProperty ("device", device);
    o->setProperty ("channel", channel);
    o->setProperty ("kind", kindName (kind));
    o->setProperty ("number", number);
    if (lsbNumber >= 0) o->setProperty ("lsb", lsbNumber);
    o->setProperty ("encoding", encodingName (encoding));
    o->setProperty ("action", action);
    if (script.isNotEmpty()) o->setProperty ("vdj", script);
    o->setProperty ("deck", deck);
    o->setProperty ("shift", shift);
    if (std::abs (scale - 1.0f) > 1e-6f) o->setProperty ("scale", scale);
    if (invert) o->setProperty ("invert", true);
    if (! ledOut) o->setProperty ("led", false);
    if (outNumber >= 0 || outChannel > 0)
    {
        auto out = std::make_unique<juce::DynamicObject>();
        if (outChannel > 0) out->setProperty ("channel", outChannel);
        if (outNumber >= 0) { out->setProperty ("kind", kindName (outKind)); out->setProperty ("number", outNumber); }
        o->setProperty ("out", juce::var (out.release()));
    }
    if (onValue != 127) o->setProperty ("on", onValue);
    if (offValue != 0) o->setProperty ("off", offValue);
    if (dimValue >= 0) o->setProperty ("dim", dimValue);
    if (outputOnly) o->setProperty ("output_only", true);
    if (rgb == Rgb::hercules) o->setProperty ("rgb", "hercules");
    if (rgb == Rgb::denonMcx) o->setProperty ("rgb", "denon_mcx");
    return juce::var (o.release());
}

int MidiBinding::encodeColour (Rgb format, juce::Colour c, float brightness)
{
    if (format == Rgb::none || c.isTransparent())
        return -1;
    // Levels per channel (some controllers have fewer red / blue steps than green). A colour never
    // rounds to black: its strongest channel keeps at least one step.
    auto level = [brightness] (juce::uint8 v, int steps) { return (int) std::lround ((double) v / 255.0 * steps * brightness); };
    int r = level (c.getRed(), 3), g = level (c.getGreen(), format == Rgb::denonMcx ? 3 : 7), b = level (c.getBlue(), 3);
    if (r == 0 && g == 0 && b == 0 && brightness > 0.0f)
    {
        const auto top = juce::jmax (c.getRed(), c.getGreen(), c.getBlue());
        if (top == c.getGreen()) g = 1; else if (top == c.getRed()) r = 1; else b = 1;
    }
    if (format == Rgb::denonMcx)
        return 1 + ((r << 4) | (g << 2) | b);
    return (r << 5) | (g << 2) | b;
}

MidiBinding MidiBinding::fromVar (const juce::var& v)
{
    MidiBinding b;
    b.device = v.getProperty ("device", "*").toString();
    b.channel = juce::jlimit (1, 16, (int) v.getProperty ("channel", 1));
    const auto k = v["kind"].toString();
    b.kind = k == "cc" ? Kind::cc : k == "pitchwheel" ? Kind::pitchWheel : Kind::note;
    b.number = (int) v["number"];
    b.lsbNumber = (int) v.getProperty ("lsb", -1);
    const auto e = v["encoding"].toString();
    b.encoding = e == "abs7" ? Encoding::absolute7 : e == "abs14" ? Encoding::absolute14
               : e == "rel_offset" ? Encoding::relativeOffset : e == "rel_twos" ? Encoding::relativeTwos
               : e == "rel_sign" ? Encoding::relativeSign : Encoding::button;
    b.action = v["action"].toString();
    b.script = v["vdj"].toString();
    if (b.script.isNotEmpty()) b.action = "vdj";
    b.deck = (int) v.getProperty ("deck", 0);
    b.shift = (bool) v.getProperty ("shift", false);
    b.scale = (float) (double) v.getProperty ("scale", 1.0);
    b.invert = (bool) v.getProperty ("invert", false);
    b.ledOut = (bool) v.getProperty ("led", true);
    if (auto out = v["out"]; out.isObject())
    {
        b.outChannel = juce::jlimit (0, 16, (int) out.getProperty ("channel", 0));
        if (out.hasProperty ("number"))
        {
            b.outKind = out["kind"].toString() == "cc" ? Kind::cc : Kind::note;
            b.outNumber = juce::jlimit (0, 127, (int) out["number"]);
        }
    }
    b.onValue = juce::jlimit (0, 127, (int) v.getProperty ("on", 127));
    b.offValue = juce::jlimit (0, 127, (int) v.getProperty ("off", 0));
    b.dimValue = juce::jlimit (-1, 127, (int) v.getProperty ("dim", -1));
    b.outputOnly = (bool) v.getProperty ("output_only", false) || Actions::isMeter (b.action);
    const auto rgb = v["rgb"].toString();
    if (rgb == "hercules") b.rgb = Rgb::hercules;
    else if (rgb == "denon_mcx") b.rgb = Rgb::denonMcx;
    return b;
}

juce::String MidiBinding::describeControl() const
{
    juce::String s = "Ch" + juce::String (channel) + " ";
    switch (kind)
    {
        case Kind::note:       s << "Nota " << number; break;
        case Kind::cc:         s << "CC " << number; break;
        case Kind::pitchWheel: s << "Pitch wheel"; break;
    }
    if (shift) s << " + SHIFT";
    return s;
}

//==============================================================================
MidiEngine::MidiEngine (Actions& a) : actions (a)
{
    load();
    refreshDevices();
}

MidiEngine::~MidiEngine()
{
    *alive = false;
    allLightsOff();
    cancelPendingUpdate();
    for (auto& in : inputs) in->stop();
}

void MidiEngine::refreshDevices()
{
    const auto before = inputNames;
    for (auto& in : inputs) in->stop();
    inputs.clear();
    inputNames.clear();
    outputs.clear();

    for (auto& d : juce::MidiInput::getAvailableDevices())
        if (auto in = juce::MidiInput::openDevice (d.identifier, this))
        {
            inputNames.add (d.name);
            in->start();
            inputs.push_back (std::move (in));
        }

    for (auto& d : juce::MidiOutput::getAvailableDevices())
        if (auto out = juce::MidiOutput::openDevice (d.identifier))
            outputs.push_back (std::move (out));

    ledSent.clear();
    for (auto& name : inputNames)
        if (! before.contains (name))
            controllerConnected (name);
}

void MidiEngine::controllerConnected (const juce::String& device)
{
    // The program follows the controller: what it reports in the next seconds (its answer to the state
    // request, the first move of each fader / knob) is taken as it is, without soft takeover.
    syncUntil[device] = juce::Time::getMillisecondCounterHiRes() + 3000.0;
    for (auto it = takeover.begin(); it != takeover.end();)
        it = it->first < map.size() && map[it->first].device == device ? takeover.erase (it) : std::next (it);

    // A moment after connecting, once the lights have been sent: "tell me where everything is". (Looked up
    // then: at start-up the controller is found before the controller library is ready.)
    juce::Timer::callAfterDelay (400, [this, device, alive = std::weak_ptr<bool> (alive)]
    {
        if (alive.expired() || stateRequest == nullptr) return;
        const auto messages = stateRequest (device);
        if (messages.empty()) return;
        syncUntil[device] = juce::Time::getMillisecondCounterHiRes() + 3000.0;
        for (auto& m : messages) send (device, m);
    });
}

juce::StringArray MidiEngine::connectedInputs() const { return inputNames; }

void MidiEngine::load()
{
    map.clear();
    sideCache.clear();
    const auto json = juce::JSON::parse (Library::dataFolder().getChildFile ("midi.json"));
    if (auto* arr = json["bindings"].getArray())
        for (auto& v : *arr)
            map.push_back (MidiBinding::fromVar (v));

    // MCX8000 mapped before 2.6: its FX TAP buttons set the effects' BPM; now they tap the deck on that
    // side (one tap = the grid there, 4+ = BPM), as DJs expect. Done once, saved.
    bool changed = false;
    for (auto& b : map)
        if (b.action == "beat_fx_tap" && b.device.containsIgnoreCase ("MCX8000") && ! b.shift
            && b.kind == MidiBinding::Kind::note && b.number == 4 && (b.channel == 9 || b.channel == 10))
        {
            b.action = "tap_tempo_side";
            b.deck = b.channel - 9;
            changed = true;
        }
    // 2.7: the MCX8000's SAMPLER button opens the STEMS page (SHIFT + SAMPLER still opens the sampler).
    // Once: the file then says version 2, so a later choice of the DJ stays.
    if (json["version"].isVoid() || (int) json["version"] < 2)
    {
        for (auto& b : map)
            if ((b.action == "pad_mode_sampler" || b.action == "pad_mode_velocity_sampler") && b.device.containsIgnoreCase ("MCX8000")
                && ! b.shift && b.kind == MidiBinding::Kind::note && (b.number == 11 || b.number == 12) && b.channel >= 5 && b.channel <= 8)
                b.action = "pad_mode_stems";
        changed = changed || ! map.empty();
    }
    if (changed) save();
}

void MidiEngine::save() const
{
    juce::Array<juce::var> arr;
    for (auto& b : map) arr.add (b.toVar());
    auto root = std::make_unique<juce::DynamicObject>();
    root->setProperty ("version", 2);
    root->setProperty ("bindings", arr);
    Library::dataFolder().getChildFile ("midi.json").replaceWithText (juce::JSON::toString (juce::var (root.release())));
}

bool MidiEngine::hasBindingsFor (const juce::String& device) const
{
    return std::any_of (map.begin(), map.end(), [&device] (const MidiBinding& b) { return b.device == device; });
}

void MidiEngine::installMapping (const juce::String& device, const std::vector<MidiBinding>& mapping)
{
    map.erase (std::remove_if (map.begin(), map.end(), [&device] (const MidiBinding& b) { return b.device == device; }), map.end());
    sideCache.clear();
    for (auto b : mapping)
    {
        b.device = device;
        map.push_back (b);
    }
    takeover.clear();
    msbValues.clear();
    ledSent.clear();
    save();
}

//==============================================================================
void MidiEngine::handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& m)
{
    if (m.isSysEx() || m.isActiveSense() || m.isMidiClock())
        return;

    int idx = -1;
    for (size_t i = 0; i < inputs.size(); ++i)
        if (inputs[i].get() == source) { idx = (int) i; break; }

    {
        const juce::ScopedLock sl (queueWriteLock);
        const auto scope = fifo.write (1);
        if (scope.blockSize1 > 0) queue[(size_t) scope.startIndex1] = { idx, m };
    }
    triggerAsyncUpdate();
}

void MidiEngine::handleAsyncUpdate()
{
    while (fifo.getNumReady() > 0)
    {
        Incoming in;
        {
            const auto scope = fifo.read (1);
            if (scope.blockSize1 <= 0) break;
            in = queue[(size_t) scope.startIndex1];
        }
        process (inputNames[in.deviceIndex], in.msg);
    }
}

void MidiEngine::inject (const juce::String& device, const juce::MidiMessage& m)
{
    process (device, m);
}

bool MidiEngine::matches (const MidiBinding& b, const juce::String& device, const juce::MidiMessage& m, bool lsb) const
{
    if (b.device != "*" && b.device != device) return false;
    if (b.outputOnly) return false;
    if (m.getChannel() != b.channel) return false;
    const int num = lsb ? b.lsbNumber : b.number;
    switch (b.kind)
    {
        case MidiBinding::Kind::note:       return (m.isNoteOn() || m.isNoteOff()) && m.getNoteNumber() == num;
        case MidiBinding::Kind::cc:         return m.isController() && m.getControllerNumber() == num;
        case MidiBinding::Kind::pitchWheel: return m.isPitchWheel() && ! lsb;
    }
    return false;
}

void MidiEngine::process (const juce::String& device, const juce::MidiMessage& m)
{
    lastText = device + "  ·  "_u + m.getDescription();
    lastTime = juce::Time::getMillisecondCounter();

    if (capture != nullptr)
    {
        capture (device, m);
        return;
    }

    if (learning.has_value())
    {
        const bool press = (m.isNoteOn() && m.getVelocity() > 0) || (m.isController() && m.getControllerValue() > 0) || m.isPitchWheel();
        if (! press) return;

        const auto* info = actions.find (learning->action);
        if (info == nullptr) { learning.reset(); return; }

        MidiBinding b;
        b.device = device;
        b.channel = m.getChannel();
        b.action = learning->action;
        b.deck = info->perDeck ? learning->deck : -1;
        b.shift = learning->shift;

        if (m.isPitchWheel())       { b.kind = MidiBinding::Kind::pitchWheel; b.encoding = MidiBinding::Encoding::absolute7; }
        else if (m.isNoteOn())      { b.kind = MidiBinding::Kind::note; b.number = m.getNoteNumber(); b.encoding = MidiBinding::Encoding::button; }
        else
        {
            b.kind = MidiBinding::Kind::cc;
            b.number = m.getControllerNumber();
            const int v = m.getControllerValue();
            if (info->type == ControlType::relative)
            {
                // 63/65 → offset-64 encoders; 1/127 → two's complement.
                b.encoding = (v > 32 && v < 96) ? MidiBinding::Encoding::relativeOffset : MidiBinding::Encoding::relativeTwos;
                if (info->id == "jog") b.scale = 1.0f / 512.0f;
            }
            else if (info->type == ControlType::absolute)
            {
                // Watch the knob for a moment: coarse + fine messages make a 14-bit control.
                b.encoding = MidiBinding::Encoding::absolute7;
                if (! learning->collecting)
                {
                    learning->collecting = true;
                    learning->device = device;
                    learning->channel = b.channel;
                    learning->seen = { b.number };
                    learning->pending = b;
                    juce::Timer::callAfterDelay (300, [this, flag = alive]
                    {
                        if (! *flag || ! learning.has_value() || ! learning->collecting) return;
                        finishLearn (learning->pending);
                    });
                }
                else if (device == learning->device && b.channel == learning->channel
                         && std::find (learning->seen.begin(), learning->seen.end(), b.number) == learning->seen.end())
                    learning->seen.push_back (b.number);
                return;
            }
            else                                          b.encoding = MidiBinding::Encoding::button;
        }

        finishLearn (b);
        return;
    }

    currentDevice = device;

    // Shift buttons first.
    for (auto& b : map)
        if (b.action == "shift" && matches (b, device, m, false))
        {
            const bool held = m.isNoteOn() ? m.getVelocity() > 0 : (m.isController() && m.getControllerValue() >= 64);
            // Some units (MCX8000) ignore the pad lights while SHIFT is down: send every light again
            // when it changes, or a light switched off meanwhile (a deleted hot cue) would stay on.
            if (held != shiftHeld[device]) resendLights = true;
            shiftHeld[device] = held;
        }

    const bool shifted = shiftHeld[device];
    bool handled = false;

    for (size_t i = 0; i < map.size(); ++i)
    {
        const auto& b = map[i];
        if (b.action == "shift" || (b.shift != shifted && b.action != "vdj")) continue;   // scripts read SHIFT themselves
        const bool isLsb = b.encoding == MidiBinding::Encoding::absolute14 && b.lsbNumber >= 0 && matches (b, device, m, true);
        if (isLsb || matches (b, device, m, false))
        {
            apply (b, i, m);
            handled = true;
        }
    }

    // While SHIFT is held, a control without a SHIFT function of its own keeps its normal one. Many
    // controllers send another message with SHIFT held (Hercules, Pioneer…): that message only has a
    // normal binding, and it must work.
    if (! handled && shifted)
        for (size_t i = 0; i < map.size(); ++i)
        {
            const auto& b = map[i];
            if (b.shift || b.action == "shift") continue;
            const bool isLsb = b.encoding == MidiBinding::Encoding::absolute14 && b.lsbNumber >= 0 && matches (b, device, m, true);
            if (isLsb || matches (b, device, m, false)) apply (b, i, m);
        }
}

void MidiEngine::finishLearn (MidiBinding b)
{
    if (! learning.has_value()) return;
    if (learning->collecting)
    {
        // CC n with CC n + 32 for the same move: n is the coarse part (MSB), n + 32 the fine one (LSB).
        const auto& s = learning->seen;
        for (int n : s)
            if (n < 32 && std::find (s.begin(), s.end(), n + 32) != s.end())
            {
                b.number = n;
                b.lsbNumber = n + 32;
                b.encoding = MidiBinding::Encoding::absolute14;
                break;
            }
    }

    // Replace whatever was on this control/layer before (both halves of a 14-bit control).
    map.erase (std::remove_if (map.begin(), map.end(), [&] (const MidiBinding& o)
    {
        const bool sameCtl = o.device == b.device && o.channel == b.channel && o.kind == b.kind && o.shift == b.shift
                          && (o.number == b.number || (b.lsbNumber >= 0 && o.number == b.lsbNumber));
        return sameCtl;
    }), map.end());
    map.push_back (b);
    takeover.clear();
    sideCache.clear();
    save();

    auto done = std::move (learning->done);
    learning.reset();
    if (done) done (b);
}

int MidiEngine::deckFor (const MidiBinding& b)
{
    if (! juce::isPositiveAndBelow (b.deck, 2)) return b.deck;
    auto it = sideCache.find (b.device);
    if (it == sideCache.end())
        it = sideCache.emplace (b.device, std::any_of (map.begin(), map.end(), [&b] (const MidiBinding& o)
                                    { return o.device == b.device && o.deck >= 2; })).first;
    return it->second ? b.deck : actions.getEngine().visibleDeck (b.deck);
}

void MidiEngine::apply (const MidiBinding& b, size_t index, const juce::MidiMessage& m)
{
    if (b.action == "vdj")
    {
        // VirtualDJ script, run as written: the value as the control gives it.
        const int raw = m.isController() ? m.getControllerValue() : m.isNoteOn() ? m.getVelocity() : m.isPitchWheel() ? m.getPitchWheelValue() : 0;
        VdjScript::Context ctx;
        ctx.deck = juce::jlimit (0, AudioEngine::numDecks - 1, deckFor (b));
        ctx.shift = shiftHeld[currentDevice];
        ctx.control = b.describeControl();
        using E = MidiBinding::Encoding;
        switch (b.encoding)
        {
            case E::button:
                ctx.input = VdjScript::Input::button;
                ctx.value = m.isNoteOff() ? 0.0f : m.isNoteOn() ? (m.getVelocity() > 0 ? 1.0f : 0.0f) : (raw >= 64 ? 1.0f : 0.0f);
                break;
            case E::absolute7:
                ctx.input = VdjScript::Input::position;
                ctx.value = m.isPitchWheel() ? (float) raw / 16383.0f : (float) raw / 127.0f;
                break;
            case E::absolute14:
                ctx.input = VdjScript::Input::position;
                if (m.isController() && m.getControllerNumber() == b.lsbNumber) ctx.value = (float) (msbValues[index] * 128 + raw) / 16383.0f;
                else { msbValues[index] = raw; ctx.value = (float) (raw * 128) / 16383.0f; }
                break;
            case E::relativeOffset: ctx.input = VdjScript::Input::turn; ctx.value = (float) (raw - 64) * b.scale; break;
            case E::relativeTwos:   ctx.input = VdjScript::Input::turn; ctx.value = (float) (raw < 64 ? raw : raw - 128) * b.scale; break;
            case E::relativeSign:   ctx.input = VdjScript::Input::turn; ctx.value = (float) ((raw & 64) ? -(raw & 63) : (raw & 63)) * b.scale; break;
        }
        if (b.invert) ctx.value = ctx.input == VdjScript::Input::position ? 1.0f - ctx.value : -ctx.value;
        if (onDispatch) onDispatch (b, ctx.deck, ctx.value);
        vdj.run (b.script, ctx);
        return;
    }

    const auto* info = actions.find (b.action);
    if (info == nullptr)
        return;

    const int raw = m.isController() ? m.getControllerValue()
                  : m.isNoteOn() ? m.getVelocity()
                  : m.isPitchWheel() ? m.getPitchWheelValue() : 0;
    float value = 0.0f;

    switch (b.encoding)
    {
        case MidiBinding::Encoding::button:
            value = m.isNoteOff() ? 0.0f : (m.isNoteOn() ? (m.getVelocity() > 0 ? 1.0f : 0.0f) : (raw >= 64 ? 1.0f : 0.0f));
            break;
        case MidiBinding::Encoding::absolute7:
            value = m.isPitchWheel() ? (float) raw / 16383.0f : (float) raw / 127.0f;
            break;
        case MidiBinding::Encoding::absolute14:
            if (m.isController() && m.getControllerNumber() == b.lsbNumber)
                value = (float) (msbValues[index] * 128 + raw) / 16383.0f;
            else
            {
                msbValues[index] = raw;
                value = (float) (raw * 128) / 16383.0f;
            }
            break;
        case MidiBinding::Encoding::relativeOffset: value = (float) (raw - 64); break;
        case MidiBinding::Encoding::relativeTwos:   value = (float) (raw < 64 ? raw : raw - 128); break;
        case MidiBinding::Encoding::relativeSign:   value = (float) ((raw & 64) ? -(raw & 63) : (raw & 63)); break;
    }

    // Only page pads need strike velocity. Other buttons retain their existing 0/1 semantics.
    if (b.encoding == MidiBinding::Encoding::button && m.isNoteOn()
        && b.action.startsWith ("pad_") && b.action.substring (4).length() == 1
        && b.action.getLastCharacter() >= '1' && b.action.getLastCharacter() <= '8')
        value = (float) raw / 127.0f;

    if (info->type == ControlType::relative) value *= b.scale;
    if (b.invert) value = info->type == ControlType::absolute ? 1.0f - value : -value;

    const int deck = info->perDeck ? deckFor (b) : -1;
    // A controller with its own deck buttons played a deck that is not on screen: show it. Only the deck's
    // own controls (play, jog, pads…): a 4-channel mixer's knobs and faders belong to every deck, the FX unit and
    // TAP of each side work on whichever deck is shown there, and what the
    // controller reports when it connects never moves the screen.
    const auto sync = syncUntil.find (b.device);
    const bool reporting = sync != syncUntil.end() && juce::Time::getMillisecondCounterHiRes() < sync->second;
    if (info->perDeck && deck >= 0 && deck == b.deck && ! actions.getEngine().isVisible (deck)
        && sideCache[b.device] && info->category != "Mixer" && ! reporting
        && info->category != "Efectos" && b.action != "tap_tempo_side"     // a side's FX unit / TAP: the deck shown there
        && (m.isController() || (m.isNoteOn() && m.getVelocity() > 0)))
        actions.getEngine().showDeck (deck);

    // Soft takeover: a fader only grabs the parameter once it reaches its current value,
    // so the engine (and the on-screen control) never jumps.
    if (info->type == ControlType::absolute)
    {
        const float cur = actions.currentValue (b.action, deck);
        if (cur >= 0.0f)
        {
            auto& tk = takeover[index];
            // Just connected, or the first move of this control: the program takes the controller's position.
            const auto sync = syncUntil.find (b.device == "*" ? currentDevice : b.device);
            if (tk.lastSent < 0.0f || (sync != syncUntil.end() && juce::Time::getMillisecondCounterHiRes() < sync->second))
                tk.caught = true;
            else if (tk.lastSent >= 0.0f && std::abs (cur - tk.lastSent) > 0.02f)
                tk.caught = false;                       // moved elsewhere (mouse, other control)
            if (! tk.caught)
            {
                if (std::abs (value - cur) > 0.04f)
                    return;
                tk.caught = true;
            }
            tk.lastSent = value;
        }
    }

    if (onDispatch) onDispatch (b, deck, value);
    actions.trigger (b.action, deck, value);
}

//==============================================================================
void MidiEngine::startLearn (const juce::String& action, int deck, bool shift, std::function<void (const MidiBinding&)> done)
{
    learning = Learn { action, deck, shift, std::move (done) };
}

void MidiEngine::cancelLearn() { learning.reset(); }

juce::MidiOutput* MidiEngine::outputFor (const juce::String& device)
{
    for (auto& o : outputs)
        if (o->getName() == device)
            return o.get();

    // Windows names the two halves of one controller "MIDIIN2 (X)" / "MIDIOUT2 (X)", and some
    // drivers add " In" / " Out": compare what is left.
    auto core = [] (juce::String n)
    {
        n = n.trim();
        for (auto* w : { "MIDIIN", "MIDIOUT" })
            if (n.startsWithIgnoreCase (w) && n.containsChar ('('))
                n = n.fromFirstOccurrenceOf ("(", false, false).upToLastOccurrenceOf (")", false, false);
        for (auto* w : { " In", " Out", " Input", " Output" })
            if (n.endsWithIgnoreCase (w))
                n = n.dropLastCharacters ((int) std::strlen (w));
        return n.trim().toLowerCase();
    };
    const auto want = core (device);
    for (auto& o : outputs)
        if (core (o->getName()) == want)
            return o.get();
    return nullptr;
}

void MidiEngine::tick()
{
    // Re-scan devices every 2 s so hot-plugged controllers just work.
    static juce::uint32 lastScan = 0;
    const auto now = juce::Time::getMillisecondCounter();
    if (now - lastScan > 2000)
    {
        lastScan = now;
        juce::StringArray names;
        for (auto& d : juce::MidiInput::getAvailableDevices()) names.add (d.name);
        if (names != inputNames)
            refreshDevices();
    }

    // Lights are never trusted to stay as sent: some units (MCX8000) ignore or repaint their pad
    // lights around SHIFT, so a light switched off meanwhile (a deleted hot cue) could stay on.
    // Everything goes out again when SHIFT changes, twice more shortly after, and every 2 s.
    bool resend = resendLights.exchange (false);
    if (resend)
        resendAt = { now + 150, now + 500 };
    for (auto& t : resendAt)
        if (t != 0 && (juce::int32) (now - t) >= 0) { t = 0; resend = true; }
    if (now - lastFullResend >= 2000) { lastFullResend = now; resend = true; }
    if (resend)
        for (auto& [key, light] : ledSent) light.value = -1;     // unknown: everything goes out again

    // One value per light. A binding on the active layer wins, with the normal layer as fallback.
    std::map<juce::String, Light> frame;
    std::array<float, AudioEngine::numDecks + 1> meters;     // decks, then master: read once
    meters.fill (-1.0f);

    for (const auto& b : map)
    {
        if (! b.ledOut || b.action == "shift" || (b.kind == MidiBinding::Kind::pitchWheel && b.outNumber < 0))
            continue;

        int value;
        const bool shifted = shiftHeld[b.device];
        const int priority = b.action == "vdj" || b.shift == shifted ? 1 : 0;
        if (Actions::isMeter (b.action))
        {
            const auto slot = (size_t) (b.action == "vu_master" ? AudioEngine::numDecks : juce::jlimit (0, AudioEngine::numDecks - 1, deckFor (b)));
            if (b.action == "platter_ring")
                value = b.offValue + juce::roundToInt (actions.platterTurn ((int) slot) * (float) (b.onValue - b.offValue));
            else
            {
                if (meters[slot] < 0.0f)
                    meters[slot] = actions.meterLevel (slot == (size_t) AudioEngine::numDecks ? -1 : (int) slot);
                value = b.offValue + juce::roundToInt (meters[slot] * (float) (b.onValue - b.offValue));
            }
        }
        else
        {
            if (b.encoding != MidiBinding::Encoding::button || (b.shift && priority == 0))
                continue;
            using L = Actions::Led;
            // A script's light: the script read as a condition ("play_pause" → playing…).
            const bool isScript = b.action == "vdj";
            Actions::Led level;
            juce::Colour colour;
            if (isScript)
            {
                VdjScript::Context ctx;
                ctx.deck = juce::jlimit (0, AudioEngine::numDecks - 1, deckFor (b));
                ctx.shift = shifted;
                const auto l = vdj.light (b.script, ctx);
                level = l.level;
                if (b.rgb != MidiBinding::Rgb::none) colour = l.colour;
            }
            else
            {
                const int ld = deckFor (b);
                level = actions.ledLevel (b.action, ld);
                // RGB pad: the action's own colour, full when on, darker when dim.
                if (b.rgb != MidiBinding::Rgb::none) colour = actions.ledColour (b.action, ld);
            }
            const int full = MidiBinding::encodeColour (b.rgb, colour, 1.0f);
            const int dim = MidiBinding::encodeColour (b.rgb, colour, 0.3f);
            const int on = full >= 0 ? full : b.onValue;
            switch (level)
            {
                case L::on:    value = on; break;
                case L::dim:   value = dim >= 0 ? dim : b.dimValue >= 0 ? b.dimValue : b.offValue; break;
                case L::blink: value = actions.blinkPhase (deckFor (b)) ? on : (dim >= 0 ? dim : b.offValue); break;
                case L::off:
                default:       value = b.offValue; break;
            }
        }

        const auto key = b.device + "|" + juce::String (b.lightChannel()) + "|" + juce::String ((int) b.lightKind()) + "|" + juce::String (b.lightNumber());
        const Light light { b.device, b.lightChannel(), b.lightKind(), b.lightNumber(), value, b.offValue, priority };
        auto [entry, inserted] = frame.try_emplace (key, light);
        if (! inserted && priority > entry->second.priority) entry->second = light;
    }

    for (const auto& [key, last] : ledSent)
        if (! frame.contains (key) && last.value != last.off)
        {
            auto off = last;
            off.value = off.off;
            frame.emplace (key, off);
        }

    for (auto& [key, light] : frame)
    {
        auto it = ledSent.find (key);
        if (it != ledSent.end() && it->second.value == light.value)
            continue;
        ledSent[key] = light;
        const auto v = (juce::uint8) juce::jlimit (0, 127, light.value);
        send (light.device, light.kind == MidiBinding::Kind::cc ? juce::MidiMessage::controllerEvent (light.channel, light.number, v)
                                                                : juce::MidiMessage::noteOn (light.channel, light.number, v));
    }
}

void MidiEngine::allLightsOff()
{
    for (auto& [key, light] : ledSent)
        if (light.value != light.off)
        {
            const auto v = (juce::uint8) juce::jlimit (0, 127, light.off);
            send (light.device, light.kind == MidiBinding::Kind::cc ? juce::MidiMessage::controllerEvent (light.channel, light.number, v)
                                                                    : juce::MidiMessage::noteOn (light.channel, light.number, v));
            light.value = light.off;
        }
}

void MidiEngine::send (const juce::String& device, const juce::MidiMessage& msg)
{
    if (onOutput)
        onOutput (device, msg);
    if (device == "*")
        for (auto& o : outputs) o->sendMessageNow (msg);
    else if (auto* o = outputFor (device))
        o->sendMessageNow (msg);
}

} // namespace om
