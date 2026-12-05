#include "AudioEngine.h"
#include "WindowsDecoder.h"
#include "FfmpegDecoder.h"
#include "../Common/Strings.h"
#include "../Library/Volumes.h"
#include "../Library/Library.h"
#include "SincResampler.h"

namespace om
{

AudioEngine::AudioEngine()
{
    registerFormats (formatManager);

    for (int i = 0; i < numDecks; ++i)
        decks[(size_t) i] = std::make_unique<Deck> (i);

    for (auto& slots : deckFxSlots)
        for (auto [slot, t] : { std::pair { 0, BeatFx::Type::echo }, std::pair { 1, BeatFx::Type::reverb }, std::pair { 2, BeatFx::Type::filter } })
        {
            slots[(size_t) slot].type = (int) t;
            slots[(size_t) slot].param = BeatFx::defaultParam (t);
            slots[(size_t) slot].wet = BeatFx::defaultLevel (t);
        }

    deviceManager.addChangeListener (this);
    startTimerHz (5);
}

AudioEngine::~AudioEngine()
{
    *alive = false;
    stopTimer();
    rec.stop();
    deviceManager.removeChangeListener (this);
    deviceManager.removeAudioCallback (this);
    deviceManager.closeAudioDevice();
    loaderPool.removeAllJobs (true, 4000);
}

void AudioEngine::initialiseDevice (const juce::XmlElement* savedState)
{
    status = DeviceStatus::initialising;
    lastError = deviceManager.initialise (0, 8, savedState, true);     // every output pair available for routing
    enableAllOutputs();
    deviceManager.addAudioCallback (this);
    updateStatus();
}

void AudioEngine::enableAllOutputs()
{
    auto setup = deviceManager.getAudioDeviceSetup();
    if (auto* d = deviceManager.getCurrentAudioDevice())
    {
        const int n = d->getOutputChannelNames().size();
        if (setup.outputChannels.countNumberOfSetBits() < n)
        {
            setup.useDefaultOutputChannels = false;
            setup.outputChannels.clear();
            setup.outputChannels.setRange (0, n, true);
            deviceManager.setAudioDeviceSetup (setup, true);
        }
    }
}

double AudioEngine::getOutputLatencyMs() const
{
    if (auto* d = deviceManager.getCurrentAudioDevice())
        return 1000.0 * (d->getOutputLatencyInSamples() + d->getCurrentBufferSizeSamples()) / juce::jmax (1.0, d->getCurrentSampleRate());
    return 0.0;
}

//==============================================================================
void AudioEngine::loadTrack (int deckIndex, const juce::File& file, TrackMeta meta, LoadCallback cb)
{
    auto& d = deck (deckIndex);
    if (d.isPlaying())
    {
        if (cb) cb (false, "El deck " + juce::String::charToString ((juce::juce_wchar) ('A' + deckIndex)) + " está reproduciendo"_u);
        return;
    }

    const int generation = ++loadGeneration[(size_t) deckIndex];
    loading[(size_t) deckIndex] = true;
    analysingOnLoad[(size_t) deckIndex] = ! meta.knownGrid.isValid();
    sendChangeMessage();

    auto aliveFlag = alive;
    loaderPool.addJob ([this, aliveFlag, deckIndex, generation, file, meta, cb]
    {
        auto result = std::make_shared<LoadedTrack>();
        juce::String error;

        std::unique_ptr<juce::AudioFormatReader> reader (openAudio (formatManager, file));
        if (reader == nullptr)
        {
            const auto volume = Volumes::rootOf (file);
            if (volume != juce::File() && Volumes::accessDenied (volume))
            {
               #if JUCE_MAC
                error = "Sin acceso al USB. Permití volúmenes extraíbles para OpenMix en Ajustes del Sistema."_u;
               #else
                error = "Sin permiso para leer la unidad."_u;
               #endif
            }
            else if (! file.existsAsFile())
                error = "El archivo no está disponible. Revisá su ubicación o reconectá la unidad."_u;
            else
            {
                const auto kind = describeAudioContent (file);
                error = "No se puede abrir «"_u + file.getFileName() + "»" + (kind.isNotEmpty() ? " (" + kind + ")" : juce::String());
                logUnreadable (file, kind);
            }
        }
        else if (reader->lengthInSamples <= 0 || reader->sampleRate <= 0)
            error = "El archivo no contiene audio";
        else if (reader->lengthInSamples >= std::numeric_limits<int>::max() - (int) reader->sampleRate)
            error = "Pista demasiado larga"_u;
        else
        {
            const int len = (int) reader->lengthInSamples;
            const int lead = Analysis::mp3TrimmedLeadSamples (file, *reader);   // same timeline as club players
            result->file = file;
            result->meta = meta;
            result->sampleRate = reader->sampleRate;
            const int pad = juce::jmax (0, lead), skip = juce::jmin (len, juce::jmax (0, -lead));
            result->audio.setSize (2, len - skip + pad);
            result->audio.clear();
            reader->read (&result->audio, pad, len - skip, skip, true, reader->numChannels > 1);
            if (reader->numChannels == 1)
                result->audio.copyFrom (1, 0, result->audio, 0, 0, len - skip + pad);

            result->wave = Analysis::computeWaveform (result->audio, result->sampleRate);
            if (result->meta.key.isEmpty())
                result->meta.key = Analysis::detectKey (result->audio, result->sampleRate);   // not analysed yet
            result->loudnessLufs = Analysis::integratedLoudness (result->audio, result->sampleRate);
            result->truePeakDb = Analysis::truePeakDb (result->audio);
            result->samplePeakDb = juce::Decibels::gainToDecibels ((double) juce::jmax (result->audio.getMagnitude (0, 0, result->numSamples()),
                                                                                        result->audio.getMagnitude (1, 0, result->numSamples())), -100.0);
            result->analysedGrid = ! meta.knownGrid.isValid() ? Analysis::detectBeatGrid (result->audio, result->sampleRate)
                                 : meta.alignGridToKicks ? Analysis::alignGridToKicks (result->audio, result->sampleRate, meta.knownGrid)
                                                         : meta.knownGrid;
            result->setGrid (result->analysedGrid);
        }

        juce::MessageManager::callAsync ([this, aliveFlag, deckIndex, generation, result, error, cb]
        {
            if (! *aliveFlag || generation != loadGeneration[(size_t) deckIndex])
                return;

            loading[(size_t) deckIndex] = false;

            if (error.isEmpty() && deck (deckIndex).isPlaying())
            {
                if (cb) cb (false, "El deck empezó a reproducir durante la carga"_u);
            }
            else if (error.isEmpty())
            {
                deck (deckIndex).setTrack (result);
                if (stemAuto.load() && deckStems[(size_t) deckIndex].load()) separateStems (deckIndex);
                // Auto-gain sits under the GAIN knob: the knob keeps its place (a controller's centred knob
                // and the screen agree) and its 0 is the level auto-gain chose; turning it adds or takes away.
                channel (deckIndex).autoTrimDb = autoGain.load() ? autoGainTrimFor (*result) : 0.0f;
                if (onTrackLoaded) onTrackLoaded (deckIndex, result->file);
                if (cb) cb (true, {});
            }
            else if (cb)
            {
                cb (false, error);
            }

            sendChangeMessage();
        });
    });
}

void AudioEngine::registerFormats (juce::AudioFormatManager& fm)
{
    fm.registerBasicFormats();
}

juce::String AudioEngine::describeAudioContent (const juce::File& file)
{
    juce::MemoryBlock h;
    if (auto in = file.createInputStream()) in->readIntoMemoryBlock (h, 64);
    if (h.getSize() == 0) return "archivo vacío"_u;
    const auto* b = static_cast<const juce::uint8*> (h.getData());
    const auto n = h.getSize();
    auto at = [&] (size_t o, const char* tag) { const auto l = strlen (tag); return n >= o + l && memcmp (b + o, tag, l) == 0; };
    if (at (0, "OggS")) return h.toString().contains ("OpusHead") ? "es Opus" : "es Ogg";
    if (n >= 16 && b[0] == 0x30 && b[1] == 0x26 && b[2] == 0xB2 && b[3] == 0x75) return "es WMA";
    if (at (0, "fLaC")) return "es FLAC";
    if (at (0, "ID3") || (n >= 2 && b[0] == 0xFF && (b[1] & 0xE0) == 0xE0)) return "es MP3";
    if (at (0, "RIFF") && at (8, "WAVE")) return "es WAV";
    if (at (0, "RF64")) return "es WAV RF64";
    if (at (0, "FORM")) return "es AIFF";
    if (at (4, "ftyp")) return "es MP4 / M4A";
    if (at (0, "caff")) return "es CAF";
    if (at (0, "\x1a\x45\xdf\xa3")) return "es WebM / MKV";
    if (at (0, "<") || at (0, "{")) return "no es audio: es una página o un error de descarga"_u;
    return "contenido desconocido";
}

void AudioEngine::logUnreadable (const juce::File& file, const juce::String& kind)
{
    // For fixing: which files did not open, what they really are, and (the first ones) a copy to look at.
    const auto dir = Library::dataFolder().getChildFile ("No se pudieron abrir");
    dir.createDirectory();
    dir.getChildFile ("lista.txt").appendText (juce::Time::getCurrentTime().toString (true, true) + "\t" + file.getFullPathName()
                                               + "\t" + juce::String (file.getSize()) + " bytes\t" + kind + "\n");
    if (dir.getNumberOfChildFiles (juce::File::findFiles) < 12 && file.getSize() < 200 * 1024 * 1024)
        file.copyFileTo (dir.getChildFile (file.getFileName()));
}

std::unique_ptr<juce::AudioFormatReader> AudioEngine::openAudio (juce::AudioFormatManager& fm, const juce::File& file)
{
    auto usable = [] (const std::unique_ptr<juce::AudioFormatReader>& r) { return r != nullptr && r->lengthInSamples > 0 && r->sampleRate > 0; };
    if (std::unique_ptr<juce::AudioFormatReader> r { fm.createReaderFor (file) }; usable (r))
        return r;
    // Windows: M4A / AAC / ALAC go to the system's own decoders first. Every other format (WMA,
    // Opus, APE, WavPack, DSD, Musepack, AC3, the sound of video files…) goes to FFmpeg first,
    // recognised by its content: the system reports a wrong sample rate for some (MPEG-TS), and
    // it stays as a fallback for anything FFmpeg cannot open.
    const bool systemFirst = file.hasFileExtension ("m4a;m4b;m4r;mp4;aac;alac;3gp;3g2");
    if (systemFirst)
        if (auto r = WindowsDecoder::open (file); usable (r))
            return r;
    if (auto r = FfmpegDecoder::open (file); usable (r))
        return r;
    if (! systemFirst)
        if (auto r = WindowsDecoder::open (file); usable (r))
            return r;
    // The extension lies (or is missing): let the built-in decoders look at the content. The MP3
    // decoder accepts almost any data as frames, so only a file that looks like MP3 goes to it.
    const bool looksMp3 = describeAudioContent (file) == "es MP3";
    for (int i = 0; i < fm.getNumKnownFormats(); ++i)
    {
        auto* format = fm.getKnownFormat (i);
        if (format->getFormatName().containsIgnoreCase ("MP3") && ! looksMp3) continue;
        if (auto in = file.createInputStream())
            if (std::unique_ptr<juce::AudioFormatReader> r { format->createReaderFor (in.release(), true) }; usable (r))
                return r;
    }
    return nullptr;
}

bool AudioEngine::separateStems (int d)
{
    if (! juce::isPositiveAndBelow (d, numDecks)) return false;
    auto& k = deck (d);
    const auto t = k.getTrack();
    const auto mode = (StemMode) stemMode.load();
    if (t == nullptr || ! StemSeparator::runtimeAvailable() || ! separator.modelInstalled (mode))
        return false;
    if (const auto s = k.getStems(); s != nullptr && s->mode == mode && ! s->hasFailed())
        return true;
    k.setStems (separator.separate (t, mode, [this, d] { return deck (d).getPosition(); }));
    return true;
}

void AudioEngine::setStemMode (StemMode m)
{
    stemMode = (int) m;
    for (int d = 0; d < numDecks; ++d)
        if (deck (d).getStems() != nullptr || (stemAuto.load() && deckStems[(size_t) d].load()))
            separateStems (d);
}

void AudioEngine::setDeckStems (int d, bool on)
{
    if (! juce::isPositiveAndBelow (d, numDecks)) return;
    deckStems[(size_t) d] = on;
    if (on) separateStems (d);
    else    deck (d).setStems (nullptr);       // the separation of this track stops (nobody holds its result)
}

void AudioEngine::setAutoGain (bool on)
{
    autoGain = on;
    for (int d = 0; d < numDecks; ++d)
    {
        const auto t = deck (d).getTrack();
        channel (d).autoTrimDb = on && t != nullptr ? autoGainTrimFor (*t) : 0.0f;
    }
}

float AudioEngine::autoGainTrimFor (const LoadedTrack& t) const
{
    if (t.loudnessLufs <= -70.0)
        return 0.0f;
    // Like rekordbox's analysis gain, but clean: a track is lifted towards the target only while its
    // peaks stay under the limiter's ceiling (its samples, and its inter-sample peaks with 2 dB of grace,
    // which the limiter rounds off unnoticed). Boosting a track already mastered to 0 dBFS would
    // only feed the limiter (louder on paper, squashed in the speakers), so such a track keeps its level.
    const double toTarget = (double) autoGainTargetLufs.load() - t.loudnessLufs;
    const double room = (double) masterLimiter.ceilingDb.load() - juce::jmax (t.samplePeakDb, t.truePeakDb - 2.0);
    return (float) juce::jlimit (-12.0, 6.0, juce::jmin (toTarget, room));
}

juce::String AudioEngine::BeatFxSection::targetName (int t)
{
    switch (t)
    {
        case ch1: return "1";
        case ch2: return "2";
        case xfA: return "XF-A";
        case xfB: return "XF-B";
        default:  return "MASTER";
    }
}

void AudioEngine::BeatFxSection::tap()
{
    const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
    const double gap = now - lastTap;
    lastTap = now;
    if (gap < 0.2 || gap > 2.0) { tapCount = 0; return; }          // 30 … 300 BPM; a long pause starts over
    tapGaps[(size_t) (tapCount % (int) tapGaps.size())] = gap;
    ++tapCount;
    if (tapCount < 2) return;
    const int k = juce::jmin (tapCount, (int) tapGaps.size());
    double sum = 0;
    for (int i = 0; i < k; ++i) sum += tapGaps[(size_t) i];
    tapBpm = (float) (60.0 * k / sum);
    timeMs = 0.0f;
}

void AudioEngine::BandSplit::prepare (double sr, int block)
{
    juce::dsp::ProcessSpec spec { sr, (juce::uint32) juce::jmax (1, block), 2 };
    lowSplit.prepare (spec);   lowSplit.setCutoffFrequency (300.0f);
    highSplit.prepare (spec);  highSplit.setCutoffFrequency (3000.0f);
    lowAllpass.prepare (spec); lowAllpass.setCutoffFrequency (3000.0f);
    lowAllpass.setType (juce::dsp::LinkwitzRileyFilterType::allpass);
}

void AudioEngine::BandSplit::split (float* l, float* r, float* restL, float* restR, int n, const std::array<bool, 3>& keep)
{
    float* io[2] = { l, r };
    float* rest[2] = { restL, restR };
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < n; ++i)
        {
            float lo, above, mid, hi;
            lowSplit.processSample (c, io[c][i], lo, above);
            highSplit.processSample (c, above, mid, hi);
            lo = lowAllpass.processSample (c, lo);
            io[c][i]   = (keep[0] ? lo : 0.0f) + (keep[1] ? mid : 0.0f) + (keep[2] ? hi : 0.0f);
            rest[c][i] = (keep[0] ? 0.0f : lo) + (keep[1] ? 0.0f : mid) + (keep[2] ? 0.0f : hi);
        }
}

void AudioEngine::runBeatFx (BeatFx& fx, BandSplit& bands, float* l, float* r, int n, const Deck& clock)
{
    const std::array<bool, 3> keep { beatFxSection.bands[0].load(), beatFxSection.bands[1].load(), beatFxSection.bands[2].load() };
    const bool allBands = (keep[0] && keep[1] && keep[2]) || ! fx.enabled.load();
    float* restL = fxRest.getWritePointer (0);
    float* restR = fxRest.getWritePointer (1);
    // The splitter keeps running (cheap) so switching bands never clicks.
    if (! allBands) bands.split (l, r, restL, restR, n, keep);
    // TAP: the effect runs on the tapped tempo, on its own clock. AUTO: on the track's grid.
    const float tapped = (&fx == &masterFx || &fx == &fxSlots[0][0] || &fx == &fxSlots[1][0]) ? beatFxSection.tapBpm.load() : 0.0f;
    if (tapped > 0.0f && ! autoMixFx.load()) fx.process (l, r, n, tapped);
    else fx.process (l, r, n, clock.getRenderedBpm(), clock.audioBlockBeat(), clock.audioBeatsPerSample());
    if (! allBands)
    {
        juce::FloatVectorOperations::add (l, restL, n);
        juce::FloatVectorOperations::add (r, restR, n);
    }
}

//==============================================================================
juce::String AudioEngine::startRecording()
{
    const auto sr = currentRate.load();
    if (sr <= 0.0)
        return "No hay dispositivo de audio activo";

    auto name = "OpenMix " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H.%M.%S") + ".wav";
    auto err = rec.start (Recorder::defaultFolder().getChildFile (name), sr);
    sendChangeMessage();
    return err;
}

void AudioEngine::stopRecording()
{
    rec.stop();
    sendChangeMessage();
}

//==============================================================================
void AudioEngine::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    prepareForTest (device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples(),
                    device->getActiveOutputChannels().countNumberOfSetBits());
}

void AudioEngine::prepareForTest (double sr, int block, int outputs)
{
    deckBuf.setSize (2, juce::jmax (block, 4096));
    cueBuf.setSize (2, juce::jmax (block, 4096));
    masterBuf.setSize (2, juce::jmax (block, 4096));
    sepBuf.setSize (2 * numDecks, juce::jmax (block, 4096));

    for (auto& d : decks) d->prepare (sr);
    for (auto& c : channels) c.prepare (sr, juce::jmax (block, 4096));
    for (auto& deckSlots : fxSlots)
        for (auto& f : deckSlots) f.prepare (sr, juce::jmax (block, 4096));
    masterFx.prepare (sr, juce::jmax (block, 4096));
    for (auto& slots : deckFxSlots)
        for (auto& f : slots) f.prepare (sr, juce::jmax (block, 4096));
    for (auto& b : fxBands) b.prepare (sr, juce::jmax (block, 4096));
    fxRest.setSize (2, juce::jmax (block, 4096));

    masterLimiter.prepare (sr, juce::jmax (block, 4096));
    masterGain.reset (sr, 0.02);
    masterGain.setCurrentAndTargetValue (masterDbToGain (masterDb.load()));

    currentRate = sr;
    currentBlock = block;
    numOutputs = outputs;
}

void AudioEngine::audioDeviceStopped()
{
    currentRate = 0.0;
    numOutputs = 0;
}

void AudioEngine::audioDeviceError (const juce::String& message)
{
    lastError = message;
}

void AudioEngine::applySync()
{
    // Who has been on air the longest? That deck is never retimed by SYNC.
    ++syncClock;

    // Seeks and cue / hot-cue jumps happen first, so a synced deck is aligned at its new place before
    // anything of it is heard (otherwise the jump would undo the alignment and phase would settle late).
    std::array<bool, numDecks> moved {};
    for (int i = 0; i < numDecks; ++i)
        decks[(size_t) i]->withAudioLock ([&] { moved[(size_t) i] = decks[(size_t) i]->audioResolveMoves(); });
    std::array<bool, numDecks> audibleNow {};
    for (int i = 0; i < numDecks; ++i)
    {
        audibleNow[(size_t) i] = decks[(size_t) i]->isAudiblyPlaying();
        if (! audibleNow[(size_t) i]) playingSince[(size_t) i] = 0;
        else if (playingSince[(size_t) i] == 0) playingSince[(size_t) i] = syncClock;
    }

    for (int i = 0; i < numDecks; ++i)
    {
        auto& d = *decks[(size_t) i];
        // The deck to follow: the chosen master; else the one playing longest; else the other side's.
        const int masterSel = masterDeck.load();
        int oi = -1;
        if (masterSel >= 0 && masterSel != i && decks[(size_t) masterSel]->hasTrack()) oi = masterSel;
        else
            for (int j = 0; j < numDecks; ++j)
                if (j != i && audibleNow[(size_t) j] && (oi < 0 || playingSince[(size_t) j] < playingSince[(size_t) oi])) oi = j;
        if (oi < 0) oi = otherDeck (i) == i ? (i + 1) % numDecks : otherDeck (i);
        auto& o = *decks[(size_t) oi];
        const bool dPlays = audibleNow[(size_t) i], oPlays = audibleNow[(size_t) oi];
        // PLAY was just pressed and nothing has sounded yet: align before the first sample.
        const bool starting = d.isPlaying() && ! dPlays && ! wasAudible[(size_t) i];
        const bool justStarted = dPlays && ! wasAudible[(size_t) i];
        wasAudible[(size_t) i] = dPlays;

        if (! d.isSyncOn())
        {
            d.setSyncRole (Deck::syncNone);
            catchingUp[(size_t) i] = false;
            d.audioSetPhaseCorrection (0.0);
            continue;
        }

        // Leader: a manually chosen master; otherwise the deck that is playing (the one playing
        // longest when both are). The track on air keeps its tempo — the incoming one adapts.
        const int masterIdx = masterDeck.load();
        bool dLeads;
        if (masterIdx >= 0)          dLeads = masterIdx == i;
        else if (dPlays && ! oPlays) dLeads = true;
        else if (oPlays && ! dPlays) dLeads = false;
        else if (dPlays && oPlays)   dLeads = playingSince[(size_t) i] < playingSince[(size_t) oi];
        else                         dLeads = o.isSyncOn() && o.getSyncStamp() > d.getSyncStamp();   // both stopped

        if (dLeads)
        {
            d.setSyncRole (Deck::syncLeads);
            d.clearSyncTarget();
            if (d.consumeJustLoaded())
                d.audioSetPitch (0.0);              // nothing to follow: the new track plays at its own tempo
            d.consumeSyncEngaged();
            d.audioSetPhaseCorrection (0.0);
            continue;
        }

        d.setSyncRole (o.isSyncOn() ? Deck::syncLinked : Deck::syncFollows);
        if (! o.isSyncOn()) d.clearSyncTarget();     // following alone: its own pitch does not move the other
        bool otherHasGrid = false, ran = false;
        d.withAudioLock ([&]
        {
            ran = true;
            o.withAudioLock ([&]
            {
                otherHasGrid = true;
                const auto dg = d.audioGrid(), og = o.audioGrid();
                if (! dg.isValid() || ! og.isValid())
                {
                    otherHasGrid = og.isValid();
                    return;
                }

                // Tempo: follow the leader (half/double time aware).
                // Each track's tempo where it is playing (grids with tempo changes follow the music).
                const double oPos = o.audioPositionSeconds(), dPos = d.audioPositionSeconds();
                double ratio = og.bpmAt (oPos) * (1.0 + o.getPitch()) / dg.bpmAt (dPos);
                if (! (ratio > 0.01)) return;          // leader stopped with its pitch fader at −100 %
                // Always the leader's real BPM (130 with 80 → 80): never double or half time.
                const double beatScale = 1.0;
                // Pitch reset on this synced deck: it heads back to its own tempo and takes the deck it
                // follows along (same proportion, so they stay locked).
                if (const double target = d.getSyncTargetBpm(); target > 0.0)
                {
                    const double oBpm = og.bpmAt (oPos);
                    const double oldEff = oBpm * (1.0 + o.getPitch());
                    const double want = target * beatScale;
                    const double rate = d.getSyncTargetRate() * beatScale;
                    const double step = rate > 0.0 ? rate * (double) syncBlockSamples / juce::jmax (1.0, currentRate.load()) : 1.0e9;
                    const double newEff = std::abs (want - oldEff) <= step ? want : oldEff + (want > oldEff ? step : -step);
                    if (newEff == want) d.clearSyncTarget();
                    if (oBpm > 0.0 && oldEff > 0.0)
                    {
                        o.audioSetPitch (newEff / oBpm - 1.0);
                        ratio *= newEff / oldEff;
                    }
                }
                d.audioSetPitch (ratio - 1.0);

                d.consumeJustLoaded();
                // A jump of the leader realigns this deck only while it is still silent; once it is
                // heard, moving its playhead because the other track jumped would cut it.
                const bool leaderJumped = moved[(size_t) oi];
                const bool pressed = d.consumeSyncEngaged();
                const bool engaged = pressed || moved[(size_t) i] || (leaderJumped && ! dPlays);
                // SYNC pressed while the deck is heard: as VirtualDJ, the beat is dragged into place quickly
                // (a short speed-up or slow-down), never a jump that would cut the sound.
                const bool smooth = pressed && dPlays && ! moved[(size_t) i] && ! starting && ! justStarted;
                if (! oPlays || ! d.isPlaying() || ! (dPlays || starting))   // a stopped deck is never moved
                {
                    d.audioSetPhaseCorrection (0.0);
                    return;
                }

                // Phase: keep beats locked continuously (not only when SYNC is pressed).
                const double oBeat = og.beatAt (oPos) / beatScale;
                const double dBeat = dg.beatAt (dPos);
                double delta = (oBeat - std::floor (oBeat)) - (dBeat - std::floor (dBeat));
                if (delta > 0.5)  delta -= 1.0;
                if (delta < -0.5) delta += 1.0;

                // Manual corrections are respected: when the DJ nudges (jog / pitch bend), the
                // resulting offset becomes the new target and sync holds it instead of undoing it.
                const bool userNudging = d.isScratching() || std::abs (d.getBend()) > 1.0e-6;
                if (engaged || starting || justStarted)
                    phaseOffset[(size_t) i] = 0.0;

                // Loops, rolls and other performance moves on either deck break the beat-for-beat
                // relation on purpose (a ½ beat loop jumps back every half beat). While one is going on,
                // sync only keeps the tempo; afterwards it holds whatever phase the DJ left.
                auto offGrid = [] (Deck& x)
                {
                    return x.isLoopActive() || x.isRolling() || x.isReverse() || x.isCensor()
                        || x.isBraking() || x.isBackspinning();
                };
                const bool performing = offGrid (d) || offGrid (o) || o.isScratching();

                // CUE held on a paused deck: the stab starts exactly on the cue point, never shifted.
                // If PLAY follows while it sounds, sync keeps the phase the DJ played it in.
                if (d.isCuePreviewing())
                {
                    wasNudging[(size_t) i] = true;
                    d.audioSetPhaseCorrection (0.0);
                    return;
                }

                if (userNudging || (performing && ! (starting || engaged)))
                {
                    catchingUp[(size_t) i] = false;
                    wasNudging[(size_t) i] = true;
                    d.audioSetPhaseCorrection (0.0);
                    return;
                }
                if (starting || engaged)
                    wasNudging[(size_t) i] = false;               // PLAY / SYNC / a jump: align for real
                if (wasNudging[(size_t) i] || (leaderJumped && dPlays && ! engaged))
                {
                    wasNudging[(size_t) i] = false;
                    phaseOffset[(size_t) i] = delta;          // keep the phase the DJ left
                }

                double err = delta - phaseOffset[(size_t) i];
                if (err > 0.5)  err -= 1.0;
                if (err < -0.5) err += 1.0;

                // The playhead is only moved before the deck is heard or when the DJ asks for it
                // (SYNC pressed, or a jump on this deck). A deck on air is never cut by sync.
                if (smooth) catchingUp[(size_t) i] = true;
                if (catchingUp[(size_t) i])
                {
                    // Up to 20 % faster or slower until the beats meet (a half beat takes about a second),
                    // then the usual hold.
                    const double errSeconds = err * dg.beatLengthAt (dPos) / ratio;
                    if (std::abs (errSeconds) < 0.002)
                    {
                        // Done. With key lock the stretcher drifts a couple of ms while it runs faster or
                        // slower: it is re-primed on the beat (crossfaded, same audio 2 ms apart, inaudible).
                        catchingUp[(size_t) i] = false;
                        d.audioSetPhaseCorrection (0.0);
                        if (d.isKeyLock()) d.audioShiftSeconds (err * dg.beatLengthAt (dPos));
                    }
                    else
                        d.audioSetPhaseCorrection (juce::jlimit (-0.2, 0.2, errSeconds / 0.12));
                }
                else if (starting || engaged || justStarted)
                {
                    d.audioShiftSeconds (err * dg.beatLengthAt (dPos));     // aligned at once (silent if starting)
                    d.audioSetPhaseCorrection (0.0);
                }
                else
                {
                    // Hold the target phase against tiny drift (≤ 1 %, inaudible).
                    const double errSeconds = err * dg.beatLengthAt (dPos) / ratio;
                    d.audioSetPhaseCorrection (juce::jlimit (-0.01, 0.01, errSeconds / 0.4));
                }
            });
        });
        if (ran && ! otherHasGrid && d.consumeJustLoaded())
            d.audioSetPitch (0.0);                            // nothing on the other deck to follow
    }
}

void AudioEngine::audioDeviceIOCallbackWithContext (const float* const*, int, float* const* outputs, int numOutputChannels,
                                                    int numSamples, const juce::AudioIODeviceCallbackContext&)
{
    ++callbackCount;

    for (int c = 0; c < numOutputChannels; ++c)
        if (outputs[c] != nullptr)
            juce::FloatVectorOperations::clear (outputs[c], numSamples);

    if (numOutputChannels < 2 || outputs[0] == nullptr || outputs[1] == nullptr || numSamples > deckBuf.getNumSamples())
        return;

    syncBlockSamples = numSamples;
    applySync();

    masterBuf.clear (0, numSamples);
    float* mL = masterBuf.getWritePointer (0);
    float* mR = masterBuf.getWritePointer (1);
    cueBuf.clear (0, numSamples);
    const int mode = outputMode.load();

    if (const float rate = autoXfPerSecond.load(); rate > 0.0f && currentRate.load() > 0.0)
    {
        const float step = rate * (float) (numSamples / currentRate.load());
        const float cur = crossfader.load(), tgt = autoXfTarget.load();
        const float next = std::abs (tgt - cur) <= step ? tgt : cur + (tgt > cur ? step : -step);
        crossfader = next;
        if (std::abs (next - tgt) < 1.0e-6f) autoXfPerSecond = 0.0f;
    }
    const float xf = crossfader.load();
    const int curve = crossfaderCurve.load();

    // BEAT FX section → the processor of each place it can sit on.
    if (! autoMixFx.load())
    {
        const auto& bx = beatFxSection;
        const int target = bx.target.load();
        auto drive = [&bx] (BeatFx& f, bool here)
        {
            f.type = bx.type.load();
            f.param = bx.param.load();
            f.wet = bx.level.load();
            f.timeMs = bx.timeMs.load();
            f.enabled = bx.on.load() && here;
        };
        for (int i = 0; i < numDecks; ++i)
        {
            const auto side = (ChannelStrip::XfAssign) channels[(size_t) i].xfAssign.load();
            drive (fxSlots[(size_t) i][0], (target == BeatFxSection::ch1 && i == visibleDeck (0))
                                             || (target == BeatFxSection::ch2 && i == visibleDeck (1))
                                             || (target == BeatFxSection::xfA && side == ChannelStrip::XfAssign::a)
                                             || (target == BeatFxSection::xfB && side == ChannelStrip::XfAssign::b));
        }
        drive (masterFx, target == BeatFxSection::master);
    }

    for (int i = 0; i < numDecks; ++i)
    {
        float* l = deckBuf.getWritePointer (0);
        float* r = deckBuf.getWritePointer (1);

        auto& ch = channels[(size_t) i];
        decks[(size_t) i]->setStemEq (stemEq.load(), ch.eqLow.load(), ch.eqMid.load(), ch.eqHigh.load());
        decks[(size_t) i]->render (l, r, numSamples);
        ch.eqFlat = decks[(size_t) i]->isStemEqActive();     // with stems the knobs act on them, not on frequencies
        sampleBank.mix (i, l, r, numSamples, currentRate.load());
        ch.processPreFader (l, r, numSamples, decks[(size_t) i]->getRenderedBpm());

        ch.meter.push (l, r, numSamples);              // channel meter: pre-fader, as on a club mixer

        if (mode != speakersOnly && ch.pfl.load())
        {
            cueBuf.addFrom (0, 0, l, numSamples);
            cueBuf.addFrom (1, 0, r, numSamples);
        }

        // Linear ramps from last block's gains avoid zipper noise on fader moves.
        auto ramp = [numSamples] (float* x, float* y, float g0, float g1)
        {
            const float step = (g1 - g0) / (float) numSamples;
            for (int s = 0; s < numSamples; ++s)
            {
                const float gs = g0 + step * (float) (s + 1);
                x[s] *= gs;
                y[s] *= gs;
            }
        };

        // Channel fader first, then the beat FX (post-fader, as on a club mixer): pulling the fader down
        // stops feeding the echo / reverb but its tail keeps ringing out at full level.
        // With an external mixer (or a unit that mixes itself) its channel fader sets the level:
        // applying ours too would turn the deck down twice.
        const float fg = mode == separateDecks ? 1.0f : ch.faderGain();
        ramp (l, r, lastFaderGain[(size_t) i], fg);
        lastFaderGain[(size_t) i] = fg;

        runBeatFx (fxSlots[(size_t) i][0], fxBands[(size_t) i], l, r, numSamples, *decks[(size_t) i]);
        {
            auto& dk = *decks[(size_t) i];
            for (auto& f : deckFxSlots[(size_t) i])
                f.process (l, r, numSamples, dk.getRenderedBpm(), dk.audioBlockBeat(), dk.audioBeatsPerSample());
        }

        if (mode == separateDecks)
        {
            // External mixer: each deck leaves on its own pair, after the channel and its FX.
            sepBuf.copyFrom (2 * i,     0, l, numSamples);
            sepBuf.copyFrom (2 * i + 1, 0, r, numSamples);
        }

        const float xg = ch.crossfaderGain (xf, curve);
        ramp (l, r, lastXfGain[(size_t) i], xg);
        lastXfGain[(size_t) i] = xg;
        for (int s = 0; s < numSamples; ++s)
        {
            mL[s] += l[s];
            mR[s] += r[s];
        }
    }

    // BEAT FX on MASTER: on the whole mix, in time with the deck heard the most.
    {
        int clock = 0;
        float best = -1.0f;
        for (int i = 0; i < numDecks; ++i)
            if (decks[(size_t) i]->isPlaying())
                if (const float heard = lastFaderGain[(size_t) i] * lastXfGain[(size_t) i]; heard > best) { best = heard; clock = i; }
        runBeatFx (masterFx, fxBands[numDecks], mL, mR, numSamples, *decks[(size_t) clock]);
    }

    // Mix headroom: two loud tracks at full fader add up 3 to 6 dB over one, and the limiter would
    // squash that. Like a DJ riding the master during a blend, the sum is kept at the power of one
    // deck: 1/√(Σ heard²), from the faders and crossfader (not the audio, so it never pumps), smoothed.
    float headroomTarget = 1.0f;
    if (mixHeadroom.load() && mode != separateDecks)
    {
        float power = 0.0f;
        for (int i = 0; i < numDecks; ++i)
            if (decks[(size_t) i]->isPlaying())
                power += juce::square (lastFaderGain[(size_t) i] * lastXfGain[(size_t) i]);
        if (power > 1.0f) headroomTarget = 1.0f / std::sqrt (power);
    }
    const float headroomCoef = 1.0f - std::exp (-1.0f / (0.25f * (float) currentRate.load()));   // ~250 ms
    masterGain.setTargetValue (masterDbToGain (masterDb.load()));
    for (int s = 0; s < numSamples; ++s)
    {
        headroomGain += (headroomTarget - headroomGain) * headroomCoef;
        const float g = masterGain.getNextValue() * headroomGain;
        mL[s] *= g;
        mR[s] *= g;
    }

    masterLimiter.process (mL, mR, numSamples);
    master.push (mL, mR, numSamples);
    rec.write (mL, mR, numSamples);

    // ── Routing to the card ──
    auto out = [&] (int c) -> float* { return juce::isPositiveAndBelow (c, numOutputChannels) ? outputs[c] : nullptr; };
    auto putStereo = [&] (int first, const float* a, const float* b)
    {
        if (auto* o = out (first))     juce::FloatVectorOperations::add (o, a, numSamples);
        if (auto* o = out (first + 1)) juce::FloatVectorOperations::add (o, b, numSamples);
    };
    const float mix = cueMix.load();
    const float pg = juce::Decibels::decibelsToGain (phonesDb.load());
    float* pL = cueBuf.getWritePointer (0);
    float* pR = cueBuf.getWritePointer (1);
    for (int s = 0; s < numSamples; ++s)                      // headphones: cue / master blend
    {
        pL[s] = (pL[s] * (1.0f - mix) + mL[s] * mix) * pg;
        pR[s] = (pR[s] * (1.0f - mix) + mR[s] * mix) * pg;
    }

    const int mc = masterChannel.load(), pc = phonesChannel.load();
    if (mode == separateDecks)
    {
        for (int i = 0; i < numDecks; ++i)
        {
            int ch = deckChannel[(size_t) i].load();
            if (i >= 2 && ch + 1 >= numOutputChannels) ch = deckChannel[(size_t) (i % 2)].load();   // shares its side's channel
            putStereo (ch, sepBuf.getReadPointer (2 * i), sepBuf.getReadPointer (2 * i + 1));
        }
        if (pc >= 0) putStereo (pc, pL, pR);
    }
    else if (mode == speakersPhones && splitMono.load())
    {
        // "Y" splitter on one stereo output: left = master (mono), right = headphones (mono).
        float* oL = out (mc);
        float* oR = out (mc + 1);
        for (int s = 0; s < numSamples; ++s)
        {
            if (oL != nullptr) oL[s] += 0.5f * (mL[s] + mR[s]);
            if (oR != nullptr) oR[s] += 0.5f * (pL[s] + pR[s]);
        }
    }
    else
    {
        putStereo (mc, mL, mR);
        if (mode == speakersPhones && pc >= 0 && pc != mc)
            putStereo (pc, pL, pR);
    }
}

//==============================================================================
void AudioEngine::changeListenerCallback (juce::ChangeBroadcaster*)
{
    updateStatus();
}

void AudioEngine::timerCallback()
{
    updateStatus();
}

void AudioEngine::updateStatus()
{
    auto* device = deviceManager.getCurrentAudioDevice();
    auto newStatus = status;
    juce::String detail;

    if (device == nullptr)
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        const bool anyDevice = type != nullptr && ! type->getDeviceNames (false).isEmpty();

        if (everHadDevice)       { newStatus = DeviceStatus::disconnected; detail = "Dispositivo desconectado"; }
        else if (! anyDevice)    { newStatus = DeviceStatus::unavailable;  detail = "No hay salidas de audio"; }
        else                     { newStatus = DeviceStatus::error;        detail = lastError.isNotEmpty() ? lastError : "Sin dispositivo seleccionado"; }
    }
    else
    {
        everHadDevice = true;
        const auto count = callbackCount.load();
        detail = device->getName() + " · "_u + juce::String (device->getCurrentSampleRate() / 1000.0, 1) + " kHz · "_u
               + juce::String (device->getCurrentBufferSizeSamples()) + " smp";

        if (count != lastSeenCount)       newStatus = DeviceStatus::running;
        else if (! device->isPlaying())   { newStatus = DeviceStatus::error; detail = lastError.isNotEmpty() ? lastError : "El dispositivo no está procesando"_u; }
        else                              newStatus = status == DeviceStatus::running ? DeviceStatus::error : DeviceStatus::initialising;

        lastSeenCount = count;
    }

    if (newStatus != status || detail != statusDetail)
    {
        status = newStatus;
        statusDetail = detail;
        sendChangeMessage();
    }
}

} // namespace om
