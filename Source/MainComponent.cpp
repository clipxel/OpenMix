#include "MainComponent.h"
#include "UI/ControlLayout.h"
#include "Common/Performance.h"

using namespace om;

//==============================================================================
/** Horizontal drag bar between the performance area and the library. */
class MainComponent::Splitter : public juce::Component, public juce::SettableTooltipClient
{
public:
    /** Every panel edge looks and works the same: a hairline with a small grip, lit while the mouse is
        on it; drag to resize, double-click to give that panel its default size back. `vertical` is a
        bar between side-by-side panels (dragged left/right). */
    explicit Splitter (bool isVertical = false) : vertical (isVertical)
    {
        setMouseCursor (vertical ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::UpDownResizeCursor);
        setRepaintsOnMouseActivity (true);
        setTooltip ("Arrastrá para cambiar el tamaño · doble clic: tamaño original"_u);
    }

    std::function<void (int delta)> onDrag;
    std::function<void()> onDragEnd, onReset;

    void setVertical (bool v)
    {
        if (v == vertical) return;
        vertical = v;
        setMouseCursor (vertical ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::UpDownResizeCursor);
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const bool hot = isMouseOverOrDragging();
        const auto line = hot ? accent() : colour (Col::line);
        auto b = getLocalBounds().toFloat();
        g.setColour (line);
        if (vertical) g.fillRect (b.withSizeKeepingCentre (hot ? 2.0f : 1.0f, b.getHeight()));
        else          g.fillRect (b.withSizeKeepingCentre (b.getWidth(), hot ? 2.0f : 1.0f));

        // Grip: three dots in the middle, on a small pill of the background so they read on the line.
        const auto c = b.getCentre();
        const float gap = 5.0f, dot = 2.5f;
        auto pill = vertical ? juce::Rectangle<float> (6.0f, 22.0f).withCentre (c) : juce::Rectangle<float> (22.0f, 6.0f).withCentre (c);
        g.setColour (colour (Col::bgApp));
        g.fillRoundedRectangle (pill, 3.0f);
        g.setColour (hot ? accent() : colour (Col::textTertiary));
        for (int i = -1; i <= 1; ++i)
        {
            const auto p = vertical ? c.translated (0.0f, (float) i * gap) : c.translated ((float) i * gap, 0.0f);
            g.fillEllipse (juce::Rectangle<float> (dot, dot).withCentre (p));
        }
    }

    void mouseDown (const juce::MouseEvent& e) override { last = vertical ? e.getScreenX() : e.getScreenY(); }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        const int now = vertical ? e.getScreenX() : e.getScreenY();
        if (onDrag && now != last) onDrag (now - last);
        last = now;
    }
    void mouseUp (const juce::MouseEvent&) override          { if (onDragEnd) onDragEnd(); }
    void mouseDoubleClick (const juce::MouseEvent&) override { if (onReset) onReset(); if (onDragEnd) onDragEnd(); }

private:
    bool vertical;
    int last = 0;
};

//==============================================================================
MainComponent::MainComponent (bool snapshot) : snapshotMode (snapshot)
{
    setOpaque (true);
    setWantsKeyboardFocus (true);

    current = Workspace::defaults();

    for (size_t v = 0; v < presetDocks.size(); ++v)
        presetDocks[v] = om::DockLayout::preset ((om::ViewLayout) v);
    videoDock = om::DockLayout::videoPreset();

    for (auto* c : std::initializer_list<juce::Component*> { &topBar, &waveforms, &fxPanel, &deckA, &mixer, &deckB, &deckC, &deckD, &libraryView })
        addAndMakeVisible (c);
    addChildComponent (settingsPanel);

    // Wiring ------------------------------------------------------------------
    topBar.onOpenSettings = [this] (int s) { settingsPanel.setBounds (getLocalBounds()); settingsPanel.show (s); };
    topBar.onToggleRecord = [this] { toggleRecord(); };

    deckA.onLoadRequest = [this] (const juce::File& f) { loadFileToDeck (f, 0); };
    deckB.onLoadRequest = [this] (const juce::File& f) { loadFileToDeck (f, 1); };
    deckC.onLoadRequest = [this] (const juce::File& f) { loadFileToDeck (f, 2); };
    deckD.onLoadRequest = [this] (const juce::File& f) { loadFileToDeck (f, 3); };
    for (auto* dv : { &deckA, &deckB, &deckC, &deckD })
        dv->onStemSettings = [this] { if (settings != nullptr) saveSettings(); settingsPanel.refreshLayoutControls(); };

    libraryView.onLoadToDeck = [this] (const TrackPtr& t, int side) { loadToDeck (t, side < 0 ? -1 : engine.visibleDeck (side)); };
    cleanDriveCache (true);                  // copies left by a previous session
    libraryView.setDrive (&drive);
    libraryView.onAddFolder = [this] { addFolder(); };
    libraryView.onReanalyse = [this] (const std::vector<TrackPtr>& sel) { reanalyse (sel); };
    library.onAnalysed = [this] (const TrackPtr& t)
    {
        // A finished analysis reaches a deck that has this track loaded, right away.
        for (int d = 0; d < AudioEngine::numDecks; ++d)
            if (auto lt = engine.deck (d).getTrack(); lt != nullptr && lt->file == t->file && t->bpm > 0.0)
                lt->setGrid ({ t->bpm, t->firstBeat });
    };
    libraryView.onAddToAutoMix = [this] (const std::vector<TrackPtr>& t) { automix.add (t); automixOpen = true; resized(); };
    topBar.onToggleAutoMix = [this] { automixOpen = ! automixOpen; resized(); };
    topBar.onToggleVideo = [this] { showVideo = ! showVideo; resized(); saveSettings(); };
    mixer.onToggleVideo = topBar.onToggleVideo;
    videoMonitor.onSettingsChanged = [this] { if (settingsReady) saveSettings(); };
    videoMonitor.onActivityChanged = [this] { topBar.setVideoState (showVideo, videoMonitor.isOutputOpen()); };
    videoMixer.onClipsChanged = [this] { if (settingsReady) saveSettings(); };
    for (auto* d : { &deckA, &deckB, &deckC, &deckD }) d->setVideoMixer (videoMixer);
    topBar.onOpenView = [this] (juce::Component& button) { showViewMenu (button); };
    topBar.onOpenWindows = [this] (juce::Component& button) { showWindowsMenu (button); };
    topBar.onFxModeChange = [this] (int m) { setFxMode (m); if (settings != nullptr) saveSettings(); };
    topBar.onOpenFeedback = [this] { showFeedback (FeedbackCard::Kind::report); };
    settingsPanel.onOpenFeedback = [this] { showFeedback (FeedbackCard::Kind::report); };
    addChildComponent (automixPanel);

    settingsPanel.currentWorkspace = [this]() -> Workspace& { return current; };
    settingsPanel.onWorkspaceEdited = [this] { applyLayout(); };
    settingsPanel.onResetSizes = [this]
    {
        const auto layout = current.layout;
        current = Workspace::defaults();
        current.layout = layout;
        for (size_t v = 0; v < presetDocks.size(); ++v)
            presetDocks[v] = om::DockLayout::preset ((om::ViewLayout) v);
        videoDock = om::DockLayout::videoPreset();
        if (activeCustom >= 0)
            for (auto* n : { &customDocks[(size_t) activeCustom].tree })
            {
                std::function<void (om::DockNode&)> back = [&back] (om::DockNode& d) { d.px = d.defaultPx; d.weight = d.defaultWeight; for (auto& c : d.children) back (c); };
                back (*n);
            }
        applyLayout();
        if (settings != nullptr) saveSettings();
    };
    settingsPanel.onClosed = [this] { grabKeyboardFocus(); };
    settingsPanel.onAudioRoutingChanged = [this] { if (settings != nullptr) saveSettings(); };
    settingsPanel.onStemsChanged = [this] { if (settings != nullptr) saveSettings(); };
    mixer.onStemEqChanged = [this] { if (settings != nullptr) saveSettings(); settingsPanel.refreshLayoutControls(); };
    libraryView.onSidebarResized = [this] { if (settings != nullptr) saveSettings(); };

    // Persist cue edits to the library so they survive reloads.
    for (int i = 0; i < AudioEngine::numDecks; ++i)
    {
        engine.deck (i).onCuesChanged = [this, i]
        {
            auto& d = engine.deck (i);
            auto t = d.getTrack();
            if (t == nullptr) return;

            if (auto lt = library.find (t->file.getFullPathName()))
            {
                lt->cuePoint = d.getCuePoint();
                for (int k = 0; k < 8; ++k)
                {
                    lt->hotCues[(size_t) k] = d.getHotCue (k);
                    lt->savedLoops[(size_t) k] = d.getSavedLoop (k);
                }
                library.trackEdited (lt);
            }

            // Tracks on external drives: cues also travel with the drive (<drive>/OpenMix/biblioteca.json).
            if (VolumeCueStore::externalVolumeFor (t->file) != juce::File())
            {
                VolumeCueStore::Cues c = cueStore.get (t->file).value_or (VolumeCueStore::Cues {});
                c.cuePoint = d.getCuePoint();
                for (int k = 0; k < 8; ++k)
                {
                    c.hotCues[(size_t) k] = d.getHotCue (k);
                    c.savedLoops[(size_t) k] = d.getSavedLoop (k);
                }
                if (const auto err = cueStore.put (t->file, c); err.isNotEmpty())
                    viewFor (i).showMessage (err, true);
            }
        };
    }

    // Beat-grid edits: local library (locked against re-analysis) or the drive's .OpenMix.
    for (int i = 0; i < AudioEngine::numDecks; ++i)
    {
        engine.deck (i).onGridChanged = [this, i]
        {
            auto& d = engine.deck (i);
            auto t = d.getTrack();
            if (t == nullptr) return;
            const auto g = d.getGrid();
            if (auto lt = library.find (t->file.getFullPathName()))
            {
                lt->setGrid (g);
                lt->gridEdited = true;
                library.trackEdited (lt);
            }
            if (VolumeCueStore::externalVolumeFor (t->file) != juce::File())
            {
                auto c = cueStore.get (t->file).value_or (VolumeCueStore::Cues {});
                if (c.cuePoint < 0.0 && d.getCuePoint() > 0.0) c.cuePoint = d.getCuePoint();
                c.bpm = g.bpm;
                c.firstBeat = g.firstBeatSeconds;
                c.tempoMap = g.isVariable() ? g.anchors : nullptr;
                if (const auto err = cueStore.put (t->file, c); err.isNotEmpty())
                    viewFor (i).showMessage (err, true);
            }
        };
    }

    engine.addChangeListener (this);
    Theme::get().addChangeListener (this);

    if (! snapshotMode)
    {
        midi = std::make_unique<MidiEngine> (actions);
        controllerLib = std::make_unique<ControllerLibrary> (*midi);
        // Controller screens (Denon MCX8000): the screens only take data after a challenge-response
        // identification that Denon gives to licensed DJ software, so OpenMix does not drive them yet.
        // ControllerScreens already speaks their data format for when that identification is available.
        if (juce::SystemStats::getEnvironmentVariable ("OPENMIX_CONTROLLER_SCREENS", {}).isNotEmpty())
            controllerScreens = std::make_unique<ControllerScreens> (engine, ControllerScreens::Browser {
                [this]() -> const std::vector<TrackPtr>& { return libraryView.visibleTracks(); },
                [this] { return libraryView.selectedIndex(); } });
        keyboard.load (om::Library::dataFolder().getChildFile ("keyboard.json"));
        settingsPanel.setControllers (midi.get(), &actions, &keyboard);
        settingsPanel.setControllerLibrary (controllerLib.get());
        topBar.setControllerLibrary (controllerLib.get());
        controllerLib->addChangeListener (this);
        settingsPanel.onControllerOnlineChanged = [this] { if (settings != nullptr) saveSettings(); };
        settingsPanel.onUpdateCheckChanged = [this] { if (settings != nullptr) saveSettings(); };
        updater.addChangeListener (this);

        juce::PropertiesFile::Options o;
        o.applicationName = "OpenMix";
        o.filenameSuffix = ".settings";
        o.folderName = Library::dataFolder().getFullPathName();
        o.osxLibrarySubFolder = "Application Support";
        settings = std::make_unique<juce::PropertiesFile> (Library::dataFolder().getChildFile ("settings.xml"), o);
        loadSettings();

        // 2.6.0 saved the update check as off by mistake (settings written while loading): switched
        // back on once for everybody; a DJ who turns it off afterwards keeps it off.
        if (! settings->containsKey ("updateCheckFixed"))
        {
            settings->setValue ("updateCheck", true);
            settings->setValue ("updateCheckFixed", true);
        }
        // Updates: a quiet check a few seconds after start (only asks if there is something new).
        settingsPanel.updateToggle.setToggleState (settings->getBoolValue ("updateCheck", true), juce::dontSendNotification);
        settingsReady = true;
        settingsPanel.computerSummary = [this] { return settings != nullptr ? settings->getValue ("perfInfo") : juce::String(); };
        settingsPanel.onPerformanceChosen = [this] (int p) { applyPerformanceProfile (p); };
        settingsPanel.onRescanComputer = [this] { scanComputer (false); };
        if (! settings->getBoolValue ("perfScanned", false))
            juce::Timer::callAfterDelay (1500, [safe = juce::Component::SafePointer<MainComponent> (this)] { if (safe) safe->scanComputer (true); });
        if (settingsPanel.updateToggle.getToggleState())
            juce::Timer::callAfterDelay (3000, [safe = juce::Component::SafePointer<MainComponent> (this)] { if (safe) safe->updater.checkForUpdates(); });

        auto audioState = settings->getXmlValue ("audioDevice");
        engine.initialiseDevice (audioState.get());
        startTimerHz (60);

        resized();
    }
    else
    {
        applyLayout();
    }

    vblank = std::make_unique<juce::VBlankAttachment> (this, [this] { frame(); });
}

MainComponent::~MainComponent()
{
    stopTimer();
    vblank = nullptr;
    if (! snapshotMode)
        saveSettings();
    updater.removeChangeListener (this);
    if (controllerLib != nullptr) controllerLib->removeChangeListener (this);
    Theme::get().removeChangeListener (this);
    engine.removeChangeListener (this);
    for (int i = 0; i < AudioEngine::numDecks; ++i)
        engine.deck (i).onCuesChanged = nullptr;
    for (int i = 0; i < AudioEngine::numDecks; ++i)
        engine.deck (i).onGridChanged = nullptr;
}

//==============================================================================
void MainComponent::cleanDriveCache (bool all)
{
    // A Drive song's copy lives while a deck has it loaded (or it is still arriving); then it goes.
    for (const auto& e : juce::RangedDirectoryIterator (om::GoogleDrive::cacheFolder(), false, "*", juce::File::findFiles))
    {
        const auto f = e.getFile();
        if (f.getFileName().endsWith (".part")) { if (all) f.deleteFile(); continue; }
        // Just arrived: a deck may still be opening and analysing it (it only shows up there once loaded).
        bool inUse = drive.isDownloading (f) || f.getLastModificationTime() > juce::Time::getCurrentTime() - juce::RelativeTime::minutes (3);
        for (int d = 0; d < AudioEngine::numDecks && ! inUse && ! all; ++d)
            if (auto lt = engine.deck (d).getTrack()) inUse = lt->file == f;
        if (! inUse) f.deleteFile();
    }
}

void MainComponent::timerCallback()
{
    {
        static juce::uint32 lastClean = 0;                    // Drive copies no deck uses any more
        const auto now = juce::Time::getMillisecondCounter();
        if (now - lastClean > 5000) { lastClean = now; cleanDriveCache (false); }
    }
    if (controllerLib != nullptr) controllerLib->tick();
    if (midi != nullptr) midi->tick();
    if (controllerScreens != nullptr) controllerScreens->tick();
}

void MainComponent::frame()
{
    // The light performance profile draws 30 frames a second (the screen may ask for 60 or 120).
    {
        static double lastFrame = 0.0;
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (now - lastFrame < 1000.0 / Performance::frameRate() - 2.0) return;
        lastFrame = now;
    }
    // Development aid: with "devcapture" in the data folder, a "capture.request" file makes OpenMix
    // save an image of its own window (capture.png) — only this window, no screen permission needed.
    {
        static juce::uint32 lastCheck = 0;
        const auto now = juce::Time::getMillisecondCounter();
        if (now - lastCheck > 400)
        {
            lastCheck = now;
            const auto dir = Library::dataFolder();
            const auto req = dir.getChildFile ("capture.request");
            if (req.existsAsFile() && dir.getChildFile ("devcapture").existsAsFile())
            {
                req.deleteFile();
                if (auto* top = getTopLevelComponent())
                {
                    const auto img = top->createComponentSnapshot (top->getLocalBounds(), true, 1.0f);
                    const auto out = dir.getChildFile ("capture.png");
                    out.deleteFile();
                    juce::FileOutputStream os (out);
                    if (os.openedOk()) juce::PNGImageFormat().writeImageToStream (img, os);
                }
            }
        }
    }

    actions.tick();
    keyboard.tick();
    automix.tick();
    topBar.setAutoMixState (automixOpen, automix.isRunning());
    if (automixPanel.isVisible()) automixPanel.refresh();

    // A side switched to deck 3 / 4 (button, controller or script): lay out the decks on screen.
    if (shownDecks != std::pair { engine.visibleDeck (0), engine.visibleDeck (1) })
        resized();
    if (waveforms.isVisible()) waveforms.refresh();
    sideView (0).refresh();
    sideView (1).refresh();
    mixer.refresh();
    if (fxPanel.isVisible())
        fxPanel.refresh();
    libraryView.refresh();
    topBar.refresh();

    // History: a track counts as played the first time it actually starts.
    for (int i = 0; i < AudioEngine::numDecks; ++i)
    {
        auto& d = engine.deck (i);
        const auto t = d.getTrack();
        if (t.get() != trackSeen[(size_t) i])
        {
            trackSeen[(size_t) i] = t.get();
            playNoted[(size_t) i] = false;
        }
        if (t != nullptr && d.isPlaying() && ! playNoted[(size_t) i])
        {
            playNoted[(size_t) i] = true;
            library.notePlayed (t->file, i);
        }
    }
}

void MainComponent::updaterChanged()
{
    using S = Updater::State;
    const auto& info = updater.available();
    switch (updater.state())
    {
        case S::available:
            showUpdateNotice (info.version, info.notes, info.size);
            break;
        case S::downloading:
        {
            if (notice == nullptr) showUpdateNotice (info.version, info.notes, info.size);
            notice->setProgress (updater.progress(), "Descargando y verificando OpenMix "_u + info.version + "…"_u);
            auto t = std::make_shared<std::function<void()>>();
            *t = [safe = juce::Component::SafePointer<MainComponent> (this), t]
            {
                if (safe == nullptr || safe->notice == nullptr || safe->updater.state() != Updater::State::downloading) return;
                safe->notice->setProgress (safe->updater.progress(), "Descargando y verificando OpenMix "_u + safe->updater.available().version + "…"_u);
                juce::Timer::callAfterDelay (100, *t);
            };
            juce::Timer::callAfterDelay (100, *t);
            break;
        }
        case S::ready:
            if (notice != nullptr) notice->setProgress (1.0, "Listo. OpenMix se vuelve a abrir con la versión nueva…"_u);
            if (settings != nullptr) saveSettings();
            updater.installAndRelaunch();                      // swaps the app as soon as OpenMix quits, then opens it
            break;
        case S::failed:
        {
            auto& n = showNotice();
            n.setEyebrow ("ACTUALIZACIÓN"_u);
            n.setTitle ("No se pudo actualizar"_u);
            n.setSubtitle (updater.error() + "\n\nPodés bajar la versión nueva desde openmix.pages.dev."_u);
            n.setButtons ("Entendido"_u, {});
            n.onButton = [this] (int) { closeNotice(); };
            break;
        }
        case S::idle:
        case S::checking:
        case S::upToDate:
            break;
    }
}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &updater) { updaterChanged(); return; }
    if (controllerLib != nullptr && source == controllerLib.get()) { controllersChanged(); return; }
    if (source == &Theme::get())
    {
        // Accent changed: everything repaints with the new token.
        repaint();
        for (auto* c : getChildren())
            c->repaint();
        return;
    }
    for (auto* v : { &deckA, &deckB, &deckC, &deckD }) v->repaint();
}

/** A unit with its own mixer (all-in-one systems, club-style controllers) mixes the decks itself: OpenMix
    must send each deck to its own channel of the unit's sound card instead of a finished mix. Done once
    per unit, only when the current sound card has the outputs for it; the user can change it back. */
void MainComponent::controllersChanged()
{
    if (settings == nullptr) return;
    for (auto& d : controllerLib->devices())
    {
        // Controllers whose MASTER / headphone knobs act on their own sound card (no MIDI): master on
        // its outputs 1–2 and headphones on 3–4, once, when that card is the one OpenMix plays on.
        if (d.status == ControllerLibrary::Status::mapped && ControllerLibrary::hasOwnSoundcard (d.profileName))
        {
            const auto* dev = engine.getDeviceManager().getCurrentAudioDevice();
            const bool onItsCard = dev != nullptr && ControllerLibrary::normalise (dev->getName()).contains (ControllerLibrary::normalise (d.profileName).fromLastOccurrenceOf ("djcontrol", false, true));
            const auto key = "ownCard_" + ControllerLibrary::normalise (d.profileName);
            if (onItsCard && ! settings->getBoolValue (key) && engine.outputChannelCount() >= 4)
            {
                settings->setValue (key, true);
                engine.outputMode = AudioEngine::speakersPhones;
                engine.splitMono = false;
                engine.masterChannel = 0;
                engine.phonesChannel = 2;
                saveSettings();
                sideView (0).showMessage (juce::String::fromUTF8 ("Salida por la placa del ") + d.profileName
                                          + juce::String::fromUTF8 (": master 1-2, auriculares 3-4 (sus perillas de volumen actúan ahí)"), false);
            }
            else if (! onItsCard && ! noteShown.contains (key))
            {
                noteShown.add (key);
                sideView (0).showMessage (juce::String::fromUTF8 ("Las perillas MASTER y de auriculares del ") + d.profileName
                                          + juce::String::fromUTF8 (" actúan en su placa de sonido: elegila como salida en Configuración › Audio"), false);
            }
        }
        if (d.status != ControllerLibrary::Status::mapped || ! ControllerLibrary::hasHardwareMixer (d.profileName))
            continue;
        const auto key = "hwMixer_" + ControllerLibrary::normalise (d.profileName);
        if (settings->getBoolValue (key) || engine.outputChannelCount() < 4)
            continue;
        settings->setValue (key, true);
        if (engine.outputMode.load() != AudioEngine::separateDecks)
        {
            engine.outputMode = AudioEngine::separateDecks;
            engine.splitMono = false;
            engine.deckChannel[0] = 0;
            engine.deckChannel[1] = 2;
            engine.phonesChannel = -1;
            saveSettings();
            deckA.showMessage (d.profileName + juce::String::fromUTF8 (" tiene mixer propio: cada deck sale por su canal"), false);
        }
    }
}

/** Effects workspace: BEAT FX (club mixer: one effect section at the mixer's side) or 3 FX per deck
    (a row of three effects above each deck). Controllers keep their own way either way. */
void MainComponent::showViewMenu (juce::Component& button)
{
    juce::PopupMenu menu;
    auto add = [this, &menu] (const juce::String& label, bool MainComponent::*visible, bool enabled = true)
    {
        menu.addItem (label, enabled, this->*visible,
            [safe = juce::Component::SafePointer<MainComponent> (this), visible]
            {
                if (auto* self = safe.getComponent())
                {
                    self->*visible = ! (self->*visible);
                    self->resized();
                    self->saveSettings();
                }
            });
    };
    menu.addSectionHeader ("Disposición"_u);
    for (const int i : viewLayoutMenuOrder)
    {
        const auto layout = (ViewLayout) i;
        menu.addItem (viewLayoutTitles[(size_t) i], true, activeCustom < 0 && current.layout == layout,
            [safe = juce::Component::SafePointer<MainComponent> (this), layout]
            {
                if (auto* self = safe.getComponent())
                {
                    self->activeCustom = -1;
                    self->current.layout = layout;
                    self->resized();
                    self->saveSettings();
                }
            });
    }
    if (! customDocks.empty())
    {
        menu.addSectionHeader ("Mis disposiciones"_u);
        for (size_t i = 0; i < customDocks.size(); ++i)
            menu.addItem (customDocks[i].name, true, activeCustom == (int) i,
                [safe = juce::Component::SafePointer<MainComponent> (this), i]
                {
                    if (auto* self = safe.getComponent(); self != nullptr && i < self->customDocks.size())
                    {
                        self->activeCustom = (int) i;
                        self->current.layout = self->customDocks[i].base;
                        self->resized();
                        self->saveSettings();
                    }
                });
    }
    menu.addSeparator();
    menu.addItem (panelEditor != nullptr ? "Salir del modo editor"_u : "Modo editor: acomodar OpenMix a tu medida…"_u,
                  [safe = juce::Component::SafePointer<MainComponent> (this)]
                  { if (auto* self = safe.getComponent()) self->setPanelEditing (self->panelEditor == nullptr); });
    menu.addItem ("Guardar disposición como…"_u,
                  [safe = juce::Component::SafePointer<MainComponent> (this)]
                  { if (auto* self = safe.getComponent()) self->saveCustomDock(); });
    menu.addItem ("Restablecer esta disposición"_u,
                  [safe = juce::Component::SafePointer<MainComponent> (this)]
                  {
                      auto* self = safe.getComponent();
                      if (self == nullptr) return;
                      om::ControlLayout::get().resetArrangement();
                      if (self->activeCustom >= 0)
                      {
                          // A saved one goes back to the built-in view it came from.
                          auto& c = self->customDocks[(size_t) self->activeCustom];
                          c.tree = om::DockLayout::preset (c.base);
                      }
                      else
                          self->activeDock() = self->usesVideoDock() ? om::DockLayout::videoPreset() : om::DockLayout::preset (self->current.layout);
                      self->resized();
                      self->saveSettings();
                  });
    if (activeCustom >= 0)
        menu.addItem ("Borrar «"_u + customDocks[(size_t) activeCustom].name + "»"_u,
                      [safe = juce::Component::SafePointer<MainComponent> (this)]
                      {
                          auto* self = safe.getComponent();
                          if (self == nullptr || self->activeCustom < 0) return;
                          om::ControlLayout::get().eraseArrangement (self->arrangementKey());
                          self->customDocks.erase (self->customDocks.begin() + self->activeCustom);
                          self->activeCustom = -1;
                          self->resized();
                          self->saveSettings();
                      });
    menu.addSectionHeader ("Paneles"_u);
    add ("Ondas", &MainComponent::showWaveforms);
    add ("Mixer", &MainComponent::showMixer);
    add ("Biblioteca", &MainComponent::showLibrary);
    add ("Video", &MainComponent::showVideo);
    add ("Efectos por deck", &MainComponent::showDeckFx, current.layout != ViewLayout::openMix || fxMode == 1);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&button));
}

void MainComponent::zoomWaveforms (double factor)
{
    if (current.layout == ViewLayout::traktor)
        for (int d = 0; d < AudioEngine::numDecks; ++d) viewFor (d).zoomLocalWaveform (factor);
    else
        waveforms.zoomBy (factor);
}

void MainComponent::setFxMode (int m)
{
    fxMode = juce::jlimit (0, 1, m);
    topBar.setFxMode (fxMode);
    resized();
}

//==============================================================================
void MainComponent::loadToDeck (const TrackPtr& t, int deck)
{
    if (t == nullptr)
        return;

    // A song in Google Drive: fetched to a temporary copy first, then loaded like any file.
    if (t->isDrive() && ! t->file.existsAsFile())
    {
        auto& view = viewFor (deck < 0 ? engine.visibleDeck (0) : deck);
        view.showMessage (juce::String::fromUTF8 ("Bajando de Google Drive…"), false);
        juce::Component::SafePointer<MainComponent> self (this);
        drive.download (t->driveId, t->file,
                        [self, deck] (float p)
                        {
                            if (self != nullptr)
                                self->viewFor (deck < 0 ? self->engine.visibleDeck (0) : deck)
                                    .showMessage (juce::String::fromUTF8 ("Bajando de Google Drive… ") + juce::String (juce::roundToInt (p * 100.0f)) + "%", false);
                        },
                        [self, t, deck] (bool ok, juce::String err)
                        {
                            if (self == nullptr) return;
                            if (ok) self->loadToDeck (t, deck);
                            else self->viewFor (deck < 0 ? self->engine.visibleDeck (0) : deck).showMessage (err, true);
                        });
        return;
    }

    if (! t->file.existsAsFile())
    {
        viewFor (deck).showMessage ("Archivo no encontrado", true);
        return;
    }

    // From the EXPLORADOR (a file of this computer not yet in the collection): add it, so its
    // analysis, cues and history are kept like any other track.
    if (! t->isExternal() && ! t->isDrive() && library.find (t->path()) == nullptr)
    {
        if (auto added = library.addTrack (t))           // keeps an analysis already done in the EXPLORADOR
        {
            loadToDeck (added, deck);
            return;
        }
    }

    if (deck < 0)
    {
        const int a = engine.visibleDeck (0), b = engine.visibleDeck (1);     // the decks on screen
        const bool aBusy = engine.deck (a).isPlaying(), bBusy = engine.deck (b).isPlaying();
        if (! aBusy && (bBusy || ! engine.deck (a).hasTrack())) deck = a;
        else if (! bBusy) deck = b;
        else
        {
            sideView (0).showMessage ("Ambos decks están reproduciendo"_u, false);
            sideView (1).showMessage ("Ambos decks están reproduciendo"_u, false);
            return;
        }
    }

    TrackMeta meta;
    meta.title = t->displayTitle();
    meta.artist = t->artist;
    meta.key = t->displayKey();
    meta.cuePoint = t->cuePoint;
    meta.hotCues = t->hotCues;
    meta.savedLoops = t->savedLoops;
    if (t->analysis == Track::Analysis::done && t->bpm > 0.0)
        meta.knownGrid = t->grid();

    if (t->isExternal())
    {
        // Exported USB: use its beat grid and cues as exported (read-only).
        const auto rb = DeviceMonitor::analysisFor (*t);    // cues only: BPM / grid are always OpenMix's
        if (rb.cuePoint >= 0.0) meta.cuePoint = rb.cuePoint;
        meta.hotCues = rb.hotCues;
        meta.savedLoops = rb.hotLoops;
        meta.key = t->detectedKey;
    }

    // Cues saved with the drive by OpenMix take precedence over the exported ones.
    if (auto c = cueStore.get (t->file))
    {
        if (c->cuePoint >= 0.0) meta.cuePoint = c->cuePoint;
        meta.hotCues = c->hotCues;
        meta.savedLoops = c->savedLoops;
        if (c->bpm > 0.0) { meta.knownGrid = c->editedGrid(); meta.alignGridToKicks = false; }   // the DJ's own grid
        else if (c->analysedBpm > 0.0) { meta.knownGrid = c->analysedGrid(); meta.alignGridToKicks = false; }
    }

    auto& view = viewFor (deck);
    engine.loadTrack (deck, t->file, meta, [this, &view, deck, t] (bool ok, const juce::String& err)
    {
        if (! ok)
        {
            // A Drive song that did not open: bring it again and retry once (a copy that arrived
            // incomplete or was touched meanwhile opens fine the second time).
            if (t->isDrive() && driveRetried.insert (t->file.getFullPathName()).second)
            {
                t->file.deleteFile();
                view.showMessage (juce::String::fromUTF8 ("Bajando de nuevo de Google Drive…"), false);
                loadToDeck (t, deck);
                return;
            }
            driveRetried.erase (t->file.getFullPathName());
            view.showMessage (err, true);
            return;
        }
        driveRetried.erase (t->file.getFullPathName());
        const auto lt = engine.deck (deck).getTrack();
        const auto g = engine.deck (deck).getGrid();
        const auto key = lt != nullptr ? lt->meta.key : juce::String();
        // A track analysed on load (exported USB): the list shows it right away.
        if (t->isExternal() && g.isValid())
        {
            // The drive's list may have been re-read meanwhile: update the row it shows now too.
            for (auto& x : { t, devices.findByPath (t->path()) })
                if (x != nullptr)
                {
                    x->setGrid (g);
                    if (key.isNotEmpty()) x->detectedKey = key;
                    x->analysis = Track::Analysis::done;
                }
            libraryView.repaint();
        }
        // Drive database: the analysis of every track played from an external drive stays on it.
        if (VolumeCueStore::externalVolumeFor (t->file) != juce::File() && g.isValid())
            if (const auto e = cueStore.noteAnalysis (t->file, g, key); e.isNotEmpty())
                view.showMessage (e, true);
    });
}

void MainComponent::reanalyse (const std::vector<TrackPtr>& tracks)
{
    for (auto& t : tracks)
    {
        if (! t->isExternal())
        {
            library.requestAnalysis (t, true);
            continue;
        }
        // Exported USB track: forget the analysis kept on the drive; analysed again now if it is
        // loaded, otherwise on its next load.
        t->bpm = 0.0;
        t->analysis = Track::Analysis::pending;
        if (auto c = cueStore.get (t->file))
        {
            c->bpm = 0.0; c->analysedBpm = 0.0;
            cueStore.put (t->file, *c);
        }
        for (int d = 0; d < AudioEngine::numDecks; ++d)
            if (auto lt = engine.deck (d).getTrack(); lt != nullptr && lt->file == t->file)
            {
                juce::Component::SafePointer<MainComponent> self (this);
                std::thread ([self, lt]
                {
                    const auto g = Analysis::detectBeatGrid (lt->audio, lt->sampleRate);
                    juce::MessageManager::callAsync ([self, lt, g]
                    {
                        if (self == nullptr || ! g.isValid()) return;
                        lt->setGrid (g);
                        if (VolumeCueStore::externalVolumeFor (lt->file) != juce::File())
                            self->cueStore.noteAnalysis (lt->file, g, {});
                    });
                }).detach();
            }
    }
}

void MainComponent::showFeedback (FeedbackCard::Kind kind, std::function<void()> after)
{
    feedback = std::make_unique<FeedbackCard> (kind);
    feedback->onDone = [this, after, kind] (bool neverAgain)
    {
        if (kind == FeedbackCard::Kind::goodbye && settings != nullptr)
        {
            if (neverAgain) settings->setValue ("feedbackOnQuit", false);
            settings->saveIfNeeded();
        }
        juce::MessageManager::callAsync ([this, after]
        {
            feedback = nullptr;
            if (after) after();
        });
    };
    addAndMakeVisible (*feedback);
    feedback->setBounds (getLocalBounds());
    feedback->toFront (true);
}

NoticeCard& MainComponent::showNotice()
{
    notice = std::make_unique<NoticeCard>();
    addAndMakeVisible (*notice);
    notice->setBounds (getLocalBounds());
    notice->toFront (true);
    return *notice;
}

void MainComponent::closeNotice()
{
    juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainComponent> (this)]
    {
        if (safe != nullptr) { safe->notice = nullptr; safe->grabKeyboardFocus(); }
    });
}

void MainComponent::showUpdateNotice (const juce::String& version, const juce::String& notes, juce::int64 bytes)
{
    auto& n = showNotice();
    n.setEyebrow ("ACTUALIZACIÓN DISPONIBLE"_u);
    n.setTitle ("Llegó OpenMix "_u + version);
    const auto headline = NoticeCard::headlineFromNotes (notes);
    n.setSubtitle (headline.isNotEmpty() ? headline : "Mejoras y correcciones para que mezcles mejor."_u);
    n.setVersions (Updater::currentVersion(), version, bytes);
    n.setPoints ("NOVEDADES"_u, NoticeCard::pointsFromNotes (notes, 4));
    n.setButtons ("Actualizar ahora"_u, "Más tarde"_u);
    n.onButton = [this] (int b)
    {
        if (b == 0) { if (! snapshotMode) updater.download(); }
        else closeNotice();
    };
}

void MainComponent::showScanNotice (const Performance::Scan& result)
{
    auto& n = showNotice();
    n.setEyebrow ("BIENVENIDO A OPENMIX"_u);
    n.setTitle ("OpenMix se ajustó a tu computadora"_u);
    n.setSubtitle ("Revisamos tu equipo y elegimos la mejor configuración para él."_u);
    const double s = juce::jmax (0.1, result.secondsPerTrack);
    std::vector<NoticeCard::Stat> stats;
    stats.push_back ({ "Procesador"_u, result.cpu.upToFirstOccurrenceOf ("@", false, false).trim() + " · "_u + juce::String (result.threads) + " núcleos"_u,
                       (float) result.threads / 16.0f });
    stats.push_back ({ "Memoria"_u, juce::String (result.ramGb) + " GB"_u, (float) result.ramGb / 32.0f });
    stats.push_back ({ "Velocidad de análisis"_u, "un tema en "_u + (s < 10 ? juce::String (s, 1) : juce::String (juce::roundToInt (s))) + " s"_u,
                       (float) juce::jlimit (0.05, 1.0, 3.0 / s) });
    n.setStats (std::move (stats));
    n.setProfiles ({ "COMPLETO", "NORMAL", "LIVIANO" }, (int) result.suggested, Performance::explain (result.suggested));
    n.setButtons ("Empezar a mezclar"_u, "Ver opciones"_u);
    n.onButton = [this] (int b)
    {
        closeNotice();
        if (b == 1) settingsPanel.show (SettingsPanel::general);
    };
}

void MainComponent::showNoticeForSnapshot (const juce::String& kind, double at)
{
    if (kind == "scan")
    {
        Performance::Scan s;
        s.cpu = "Apple M5 Pro"; s.cores = 15; s.threads = 15; s.ramGb = 24; s.secondsPerTrack = 2.3; s.suggested = Performance::Profile::full;
        showScanNotice (s);
    }
    else
    {
        const auto notes = juce::File (juce::File::getCurrentWorkingDirectory().getChildFile (".github/release-notes/v2.8.1.md")).loadFileAsString();
        showUpdateNotice ("2.9.0", notes, 37'400'000);
        if (kind == "download") notice->setProgress (0.62, "Descargando y verificando OpenMix 2.9.0…"_u);
    }
    notice->freezeAt (at);
}

void MainComponent::applyPerformanceProfile (int profile)
{
    const auto p = (Performance::Profile) juce::jlimit (0, 2, profile);
    Performance::setCurrent (p);
    if (p == Performance::Profile::light)
    {
        // Stems only when the DJ asks for them (the STEMS button of a deck).
        engine.setStemAuto (false);
        for (int d = 0; d < AudioEngine::numDecks; ++d) engine.deckStems[(size_t) d] = false;
    }
    else
    {
        if (p == Performance::Profile::normal) engine.setStemMode (StemMode::fast);
        engine.setStemAuto (true);
        for (int d = 0; d < AudioEngine::numDecks; ++d) engine.deckStems[(size_t) d] = true;
    }
    settingsPanel.refreshLayoutControls();
    settingsPanel.refreshPerformance();
    saveSettings();
    repaint();
}

void MainComponent::scanComputer (bool firstTime)
{
    if (snapshotMode || settings == nullptr) return;
    settingsPanel.setScanning (true);
    juce::Thread::launch ([safe = juce::Component::SafePointer<MainComponent> (this), firstTime]
    {
        const auto result = Performance::scan();
        juce::MessageManager::callAsync ([safe, result, firstTime]
        {
            if (safe == nullptr) return;
            auto& self = *safe;
            self.settings->setValue ("perfInfo", result.summary());
            self.settings->setValue ("perfScanned", true);
            self.applyPerformanceProfile ((int) result.suggested);
            self.settingsPanel.setScanning (false);
            if (firstTime) self.showScanNotice (result);
        });
    });
}

void MainComponent::confirmQuit (std::function<void()> quit)
{
    static bool asking = false;
    if (snapshotMode) { quit(); return; }
    if (asking) return;

    int playing = 0;
    for (int d = 0; d < AudioEngine::numDecks; ++d)
        if (engine.deck (d).isPlaying()) ++playing;

    juce::String msg;
    if (playing > 0)          msg << (playing == 1 ? "Hay un deck sonando. "_u : "Hay decks sonando. "_u) << "Al cerrar se corta el audio"_u;
    if (videoMonitor.isOutputOpen()) msg << (msg.isEmpty() ? "Al cerrar se corta" : " y") << " la salida de video"_u;
    if (msg.isNotEmpty()) msg << ".";

    asking = true;
    juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                      .withIconType (playing > 0 ? juce::MessageBoxIconType::WarningIcon : juce::MessageBoxIconType::QuestionIcon)
                                      .withTitle ("¿Cerrar OpenMix?"_u)
                                      .withMessage (msg)
                                      .withButton ("Cerrar")
                                      .withButton ("Cancelar")
                                      .withAssociatedComponent (this),
                                  [then = std::move (quit)] (int r) { asking = false; if (r == 1) then(); });
}

bool MainComponent::offerFeedbackBeforeQuit (std::function<void()> quit)
{
    if (settings == nullptr || snapshotMode || feedback != nullptr) return false;
    const int closes = settings->getIntValue ("closeCount", 0) + 1;
    settings->setValue ("closeCount", closes);
    settings->saveIfNeeded();
    if (! settings->getBoolValue ("feedbackOnQuit", true) || ! (closes == 2 || (closes > 2 && closes % 8 == 0)))
        return false;
    showFeedback (FeedbackCard::Kind::goodbye, std::move (quit));
    return true;
}

void MainComponent::loadFileToDeck (const juce::File& f, int deck)
{
    // Dropped from Finder: add to the collection so tags, cues and history persist.
    if (auto t = library.addFile (f))
        loadToDeck (t, deck);
    else
        viewFor (deck).showMessage ("Formato no soportado", true);
}

void MainComponent::addFolder()
{
    chooser = std::make_unique<juce::FileChooser> ("Agregar carpeta de música"_u,
                                                   juce::File::getSpecialLocation (juce::File::userMusicDirectory));
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                          [this] (const juce::FileChooser& fc)
    {
        const auto dir = fc.getResult();
        if (dir.isDirectory())
            library.addFolder (dir);
    });
}

void MainComponent::toggleRecord()
{
    if (engine.recorder().isRecording())
    {
        const auto file = engine.recorder().getFile();
        engine.stopRecording();
        juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                          .withIconType (juce::MessageBoxIconType::NoIcon)
                                          .withTitle ("Grabación guardada"_u)
                                          .withMessage (file.getFullPathName())
                                          .withButton ("Mostrar en Finder")
                                          .withButton ("OK"),
                                      [file] (int r) { if (r == 1) file.revealToUser(); });
        return;
    }

    const auto err = engine.startRecording();
    if (err.isNotEmpty())
        juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                          .withIconType (juce::MessageBoxIconType::WarningIcon)
                                          .withTitle ("No se pudo grabar")
                                          .withMessage (err)
                                          .withButton ("OK"), nullptr);
}

//==============================================================================
void MainComponent::applyLayout()
{
    resized();
    repaint();
}

//==============================================================================
void MainComponent::loadSettings()
{
    for (int i = 0; i < Sampler::numSlots; ++i)
        if (const auto path = settings->getValue ("sample" + juce::String (i)); path.isNotEmpty())
            engine.sampler().load (i, juce::File (path), engine.getFormatManager());

    if (controllerLib != nullptr)
        controllerLib->setOnlineLookup (settings->getBoolValue ("controllerOnlineLookup", true));

    if (auto accentHex = settings->getValue ("accent"); accentHex.isNotEmpty())
        Theme::get().setAccent (juce::Colour::fromString (accentHex));

    // Older versions stored a named workspace; only its sizes matter now.
    auto saved = juce::JSON::parse (settings->getValue ("layout"));
    if (! saved.isObject())
        saved = juce::JSON::parse (settings->getValue ("currentWorkspace"));
    current = saved.isObject() ? Workspace::fromVar (saved) : Workspace::defaults();
    docksFromVar (juce::JSON::parse (settings->getValue ("panels")));
    om::ControlLayout::get().fromVar (juce::JSON::parse (settings->getValue ("controls")));
    showWaveforms = settings->getBoolValue ("showWaveforms", true);
    showMixer = settings->getBoolValue ("showMixer", true);
    showLibrary = settings->getBoolValue ("showLibrary", true);
    showDeckFx = settings->getBoolValue ("showDeckFx", true);
    showVideo = settings->getBoolValue ("showVideo", false);
    videoMixer.loadState (juce::JSON::parse (settings->getValue ("video")));
    videoMonitor.setOutputDisplay (settings->getIntValue ("videoDisplay", 1));
    applyLayout();

    libraryView.setColumnState (settings->getValue ("columns"));
    libraryView.setSidebarWidth (settings->getIntValue ("librarySidebar", om::Size::sidebarWidth));
    libraryView.setTextSize (settings->getIntValue ("libraryText", 0));
    engine.crossfaderCurve = settings->getIntValue ("xfCurve", 0);
    // QUANTIZE: one switch for all decks (older settings had one per deck: deck 1's wins).
    engine.deck (0).setQuantize (settings->getBoolValue ("quantize", settings->getBoolValue ("quantize1", true)));
    engine.deck (0).setQuantizeBeats (settings->getDoubleValue ("quantizeBeats", settings->getDoubleValue ("quantizeBeats1", 1.0)));
    for (int d = 0; d < AudioEngine::numDecks; ++d)
    {
        engine.deck (d).setVinylMode (settings->getBoolValue ("vinylMode", true));   // every deck starts as Settings says (on), like Serato
        engine.deck (d).setKeyLock (settings->getBoolValue ("keyLock" + juce::String (d + 1), true));
        engine.channel (d).colorType = juce::jlimit (0, (int) ChannelStrip::Color::numColors - 1, settings->getIntValue ("colorFx" + juce::String (d + 1), 0));
    }
    {
        // SOUND COLOR FX lit button (−1: none) and its PARAMETER; BEAT FX section.
        const int color = juce::jlimit (-1, (int) ChannelStrip::Color::numColors - 1, settings->getIntValue ("colorFxSelected", (int) ChannelStrip::Color::filter));
        for (int d = 0; d < AudioEngine::numDecks; ++d)
        {
            if (color >= 0) engine.channel (d).colorType = color;
            engine.channel (d).colorOn = color >= 0;
            engine.channel (d).colorParam = (float) settings->getDoubleValue ("colorFxParam", 0.5);
        }
        auto& bx = engine.beatFx();
        const auto savedType = (BeatFx::Type) juce::jlimit (0, (int) BeatFx::Type::numTypes - 1, settings->getIntValue ("beatFxType", (int) BeatFx::Type::echo));
        bx.select (BeatFx::offered (savedType) ? savedType : BeatFx::Type::echo);
        if (bx.type.load() != (int) BeatFx::Type::reverb)                 // REVERB always starts at its 90 %
            bx.param = (float) settings->getDoubleValue ("beatFxBeat", bx.param.load());
        bx.level = (float) settings->getDoubleValue ("beatFxLevel", bx.level.load());
        bx.target = juce::jlimit (0, (int) AudioEngine::BeatFxSection::numTargets - 1, settings->getIntValue ("beatFxChannel", AudioEngine::BeatFxSection::master));
        for (int k = 0; k < 3; ++k) bx.bands[(size_t) k] = settings->getBoolValue ("beatFxBand" + juce::String (k), true);
    }
    setFxMode (settings->getIntValue ("fxMode", 0));
    engine.limiter().enabled = settings->getBoolValue ("limiterOn", true);
    engine.outputMode = settings->getIntValue ("outputMode", om::AudioEngine::speakersPhones);
    engine.masterChannel = settings->getIntValue ("masterChannel", 0);
    engine.phonesChannel = settings->getIntValue ("phonesChannel", 2);
    engine.deckChannel[0] = settings->getIntValue ("deck1Channel", 0);
    engine.deckChannel[1] = settings->getIntValue ("deck2Channel", 2);
    engine.deckChannel[2] = settings->getIntValue ("deck3Channel", 4);
    engine.deckChannel[3] = settings->getIntValue ("deck4Channel", 6);
    engine.splitMono = settings->getBoolValue ("splitMono", false);
    engine.limiter().ceilingDb = (float) settings->getDoubleValue ("limiterCeiling", -0.5);
    engine.autoGain = settings->getBoolValue ("autoGain", true);
    engine.autoGainTargetLufs = (float) settings->getDoubleValue ("autoGainTarget", -9.0);
    engine.mixHeadroom = settings->getBoolValue ("mixHeadroom", true);
    engine.stemMode = juce::jlimit (0, 1, settings->getIntValue ("stemMode", (int) om::StemMode::fast));
    // Once: RÁPIDO becomes the default for everyone (CALIDAD stays one click away in Configuración).
    if (! settings->getBoolValue ("stemFastDefault", false))
    {
        engine.stemMode = (int) om::StemMode::fast;
        settings->setValue ("stemFastDefault", true);
    }
    engine.stemAuto = settings->getBoolValue ("stemAuto", true);
    {
        const auto onOff = settings->getValue ("deckStems", "1111");
        for (int d = 0; d < AudioEngine::numDecks; ++d)
            engine.deckStems[(size_t) d] = onOff[d] != '0';
    }
    engine.stemEq = settings->getBoolValue ("stemEq", false);
    Performance::setCurrent ((Performance::Profile) juce::jlimit (0, 2, settings->getIntValue ("perfProfile", 0)));
    for (int d = 0; d < AudioEngine::numDecks; ++d) engine.deck (d).setAutoCue (settings->getBoolValue ("autoCue", true));
}

void MainComponent::saveSettings()
{
    // Never while the settings are being read: a control set during loading (sidebar width, text size…)
    // would write the defaults of everything not read yet (updates were saved as "off" that way).
    if (settings == nullptr || ! settingsReady)
        return;

    for (int i = 0; i < Sampler::numSlots; ++i)
        settings->setValue ("sample" + juce::String (i), engine.sampler().file (i).getFullPathName());

    settings->setValue ("showWaveforms", showWaveforms);
    settings->setValue ("showMixer", showMixer);
    settings->setValue ("showLibrary", showLibrary);
    settings->setValue ("showDeckFx", showDeckFx);
    settings->setValue ("showVideo", showVideo);
    settings->setValue ("video", juce::JSON::toString (videoMixer.saveState(), true));
    settings->setValue ("videoDisplay", videoMonitor.outputDisplay());
    settings->setValue ("accent", accent().toString());
    if (controllerLib != nullptr)
        settings->setValue ("controllerOnlineLookup", controllerLib->onlineLookup());
    settings->setValue ("updateCheck", settingsPanel.updateToggle.getToggleState());
    settings->setValue ("layout", juce::JSON::toString (current.toVar(), true));
    settings->setValue ("panels", juce::JSON::toString (docksToVar(), true));
    settings->setValue ("controls", juce::JSON::toString (om::ControlLayout::get().toVar(), true));
    for (auto* oldKey : { "workspaces", "currentWorkspace", "currentIsCustom" })
        settings->removeValue (oldKey);
    settings->setValue ("columns", libraryView.getColumnState());
    settings->setValue ("librarySidebar", libraryView.getSidebarWidth());
    settings->setValue ("libraryText", libraryView.getTextSize());
    settings->setValue ("xfCurve", engine.crossfaderCurve.load());
    settings->setValue ("quantize", engine.deck (0).isQuantizeOn());              // one switch for all decks
    settings->setValue ("quantizeBeats", engine.deck (0).getQuantizeBeats());
    for (int d = 0; d < AudioEngine::numDecks; ++d)
    {
        settings->setValue ("keyLock" + juce::String (d + 1), engine.deck (d).isKeyLock());
        settings->setValue ("colorFx" + juce::String (d + 1), engine.channel (d).colorType.load());
    }
    settings->setValue ("colorFxSelected", engine.channel (0).colorOn.load() ? engine.channel (0).colorType.load() : -1);
    settings->setValue ("colorFxParam", engine.channel (0).colorParam.load());
    {
        const auto& bx = engine.beatFx();
        settings->setValue ("beatFxType", bx.type.load());
        settings->setValue ("beatFxBeat", bx.param.load());
        settings->setValue ("beatFxLevel", bx.level.load());
        settings->setValue ("beatFxChannel", bx.target.load());
        for (int k = 0; k < 3; ++k) settings->setValue ("beatFxBand" + juce::String (k), bx.bands[(size_t) k].load());
    }
    settings->setValue ("fxMode", fxMode);
    settings->setValue ("limiterOn", engine.limiter().enabled.load());
    settings->setValue ("outputMode", engine.outputMode.load());
    settings->setValue ("masterChannel", engine.masterChannel.load());
    settings->setValue ("phonesChannel", engine.phonesChannel.load());
    settings->setValue ("deck1Channel", engine.deckChannel[0].load());
    settings->setValue ("deck2Channel", engine.deckChannel[1].load());
    settings->setValue ("deck3Channel", engine.deckChannel[2].load());
    settings->setValue ("deck4Channel", engine.deckChannel[3].load());
    settings->setValue ("splitMono", engine.splitMono.load());
    settings->setValue ("limiterCeiling", engine.limiter().ceilingDb.load());
    settings->setValue ("autoGain", engine.autoGain.load());
    settings->setValue ("autoGainTarget", engine.autoGainTargetLufs.load());
    settings->setValue ("mixHeadroom", engine.mixHeadroom.load());
    settings->setValue ("stemMode", engine.stemMode.load());
    settings->setValue ("stemAuto", engine.stemAuto.load());
    settings->setValue ("perfProfile", (int) Performance::current());
    {
        juce::String onOff;
        for (int d = 0; d < AudioEngine::numDecks; ++d) onOff << (engine.deckStems[(size_t) d].load() ? "1" : "0");
        settings->setValue ("deckStems", onOff);
    }
    settings->setValue ("stemEq", engine.stemEq.load());
    settings->setValue ("autoCue", engine.deck (0).isAutoCue());
    if (auto xml = engine.getDeviceManager().createStateXml())
        settings->setValue ("audioDevice", xml.get());
    settings->saveIfNeeded();
}

//==============================================================================
bool MainComponent::keyPressed (const juce::KeyPress& k)
{
    if (k == juce::KeyPress ('f', juce::ModifierKeys::commandModifier, 0))
    {
        libraryView.focusSearch();
        return true;
    }
    if (k == juce::KeyPress (',', juce::ModifierKeys::commandModifier, 0))
    {
        settingsPanel.setBounds (getLocalBounds());
        settingsPanel.show (SettingsPanel::audio);
        return true;
    }
    return keyboard.keyPressed (k);
}

void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (colour (Col::bgApp));
}

juce::var MainComponent::docksToVar() const
{
    auto o = std::make_unique<juce::DynamicObject>();
    juce::Array<juce::var> presets, customs;
    for (const auto& p : presetDocks) presets.add (p.toVar());
    for (const auto& c : customDocks)
    {
        auto e = std::make_unique<juce::DynamicObject>();
        e->setProperty ("name", c.name);
        e->setProperty ("base", (int) c.base);
        e->setProperty ("tree", c.tree.toVar());
        customs.add (juce::var (e.release()));
    }
    o->setProperty ("presets", presets);
    o->setProperty ("customs", customs);
    o->setProperty ("active", activeCustom);
    o->setProperty ("video", videoDock.toVar());
    return juce::var (o.release());
}

void MainComponent::docksFromVar (const juce::var& v)
{
    // A saved arrangement is kept only if it still holds every panel (a newer version may add some).
    auto complete = [] (const om::DockNode& n)
    {
        for (int p = 0; p < (int) om::PanelId::count; ++p)
            if (! n.contains ((om::PanelId) p)) return false;
        return true;
    };
    if (auto* presets = v["presets"].getArray())
        for (int i = 0; i < juce::jmin (presets->size(), (int) presetDocks.size()); ++i)
        {
            auto n = om::DockNode::fromVar ((*presets)[i]);
            if (complete (n)) presetDocks[(size_t) i] = n;
        }
    if (v["video"].isObject())
        if (auto n = om::DockNode::fromVar (v["video"]); complete (n)) videoDock = n;
    customDocks.clear();
    if (auto* customs = v["customs"].getArray())
        for (const auto& c : *customs)
        {
            CustomDock d;
            d.name = c["name"].toString();
            d.base = (om::ViewLayout) juce::jlimit (0, (int) om::viewLayoutNames.size() - 1, (int) c["base"]);
            d.tree = om::DockNode::fromVar (c["tree"]);
            if (d.name.isNotEmpty() && complete (d.tree)) customDocks.push_back (d);
        }
    activeCustom = juce::jlimit (-1, (int) customDocks.size() - 1, (int) v.getProperty ("active", -1));
}

void MainComponent::saveCustomDock()
{
    auto* w = new juce::AlertWindow ("Guardar disposición"_u, "Nombre para esta disposición de paneles:"_u, juce::MessageBoxIconType::NoIcon);
    const auto suggestion = activeCustom >= 0 ? customDocks[(size_t) activeCustom].name
                                              : juce::String (om::viewLayoutTitles[(size_t) current.layout]) + " (mía)"_u;
    w->addTextEditor ("name", suggestion);
    w->addButton ("Guardar", 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton ("Cancelar", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create (
        [safe = juce::Component::SafePointer<MainComponent> (this), w] (int r)
        {
            auto* self = safe.getComponent();
            if (self == nullptr || r != 1) return;
            const auto name = w->getTextEditorContents ("name").trim();
            if (name.isEmpty()) return;
            CustomDock d { name, self->current.layout, self->activeDock() };
            om::ControlLayout::get().copyArrangement (self->arrangementKey(), "mía:" + name);
            for (size_t i = 0; i < self->customDocks.size(); ++i)
                if (self->customDocks[i].name == name)
                {
                    self->customDocks[i] = d;                    // same name: replaced
                    self->activeCustom = (int) i;
                    self->saveSettings();
                    return;
                }
            self->customDocks.push_back (d);
            self->activeCustom = (int) self->customDocks.size() - 1;
            self->saveSettings();
        }), true);
}

//==============================================================================
/** Modo editor. PANELES: every panel shows its name; drag one onto another and drop it on that panel's
    left, right, top or bottom half to place it there, or on its middle to swap the two; × closes it.
    CONTROLES: every control of every panel (PLAY, CUE, REV, knobs, pads…) can be dragged on a grid,
    resized from its corner, hidden or put back. The handles between panels keep working underneath. */
class MainComponent::PanelEditor : public juce::Component
{
public:
    explicit PanelEditor (MainComponent& m) : main (m)
    {
        done.onClick = [this] { main.setPanelEditing (false); };
        addAndMakeVisible (done);
        mode.setCompact (true);
        mode.onChange = [this] (int) { selected = nullptr; repaint(); };
        addAndMakeVisible (mode);
        setWantsKeyboardFocus (true);
    }

    bool editingControls() const noexcept { return mode.getSelected() == 1; }
    void setControlsMode()                { mode.setSelected (1); selected = nullptr; repaint(); }

    void resized() override
    {
        auto bar = toolbar();
        done.setBounds (bar.removeFromRight (90).reduced (6));
        mode.setBounds (bar.removeFromRight (210).reduced (4, 9));
    }

    juce::Rectangle<int> toolbar() const
    {
        return juce::Rectangle<int> (juce::jmin (getWidth() - 24, 980), 48).withCentre ({ getWidth() / 2, getHeight() - 36 });
    }

    bool hitTest (int x, int y) override
    {
        if (toolbar().contains (x, y)) return true;
        const auto p = juce::Point<int> (x, y) + getPosition();
        if (! editingControls())
        {
            if (p.y < Size::topBar) return false;                    // the top bar works as usual
            for (const auto& h : main.dockHandles)
                if (h.bounds.contains (p)) return false;            // resizing stays possible
        }
        return true;
    }

    void paint (juce::Graphics& g) override
    {
        if (editingControls()) paintControls (g);
        else paintPanels (g);

        // Floating toolbar: MODO EDITOR, what to do, PANELES · CONTROLES, Listo.
        auto bar = toolbar().toFloat();
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        g.fillRoundedRectangle (bar.translated (0, 3), Radius::lg);
        g.setColour (colour (Col::bgRaised));
        g.fillRoundedRectangle (bar, Radius::lg);
        g.setColour (accent());
        g.drawRoundedRectangle (bar.reduced (0.5f), Radius::lg, 1.0f);
        auto t = bar.reduced ((float) Space::lg, 0).withTrimmedRight (300.0f);
        Text::draw (g, "MODO EDITOR"_u, t.removeFromLeft (112.0f), font (Type::label, Weight::bold), accent(), juce::Justification::centredLeft);
        const auto help = editingControls()
            ? "Arrastrá cualquier control; la esquina cambia el tamaño. Flechas: mover · Shift+flechas: tamaño · clic derecho: ocultar o volver"_u
            : "Arrastrá un panel sobre otro: a un costado o al centro para intercambiar · × lo cierra · los bordes cambian tamaños"_u;
        Text::draw (g, help, t, font (Type::micro), colour (Col::textPrimary), juce::Justification::centredLeft);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (toolbar().contains (e.getPosition())) return;
        if (editingControls()) { controlDown (e); return; }

        dragging = false;
        pressed = false;
        const auto at = e.getPosition() + getPosition();
        if (const auto* p = panelAt (at))
        {
            if (closeBox (*p).contains (e.getPosition().toFloat()) && main.closePanel (p->panel)) { repaint(); return; }
            from = p->panel;
            pressed = true;
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (editingControls()) { controlDrag (e); return; }
        if (! pressed || e.getDistanceFromDragStart() < 6) return;
        dragging = true;
        const auto at = e.getPosition() + getPosition();
        hasTarget = false;
        if (const auto* p = panelAt (at); p != nullptr && p->panel != from)
        {
            target = *p;
            hasTarget = true;
            const auto b = p->bounds.toFloat();
            const float fx = (float) (at.x - b.getX()) / b.getWidth(), fy = (float) (at.y - b.getY()) / b.getHeight();
            const float edge = 0.3f;
            if (fx > edge && fx < 1 - edge && fy > edge && fy < 1 - edge) zone = om::DockLayout::Zone::swap;
            else
            {
                const float dl = fx, dr = 1 - fx, dt = fy, db = 1 - fy;      // the nearest edge wins
                const float m = juce::jmin (juce::jmin (dl, dr), juce::jmin (dt, db));
                zone = m == dl ? om::DockLayout::Zone::left : m == dr ? om::DockLayout::Zone::right
                     : m == dt ? om::DockLayout::Zone::above : om::DockLayout::Zone::below;
            }
        }
        repaint();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (editingControls()) { controlUp (e); return; }
        if (dragging && hasTarget && om::DockLayout::move (main.activeDock(), from, target.panel, zone))
        {
            main.resized();
            main.saveSettings();
        }
        dragging = hasTarget = pressed = false;
        repaint();
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        if (! editingControls()) return;
        hover = controlAt (e.getPosition() + getPosition());
        const bool corner = selected != nullptr && hover.control == selected.getComponent() && cornerOf (hover).contains (e.getPosition());
        setMouseCursor (corner ? juce::MouseCursor::BottomRightCornerResizeCursor
                               : hover.control != nullptr ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
        repaint();
    }

    bool keyPressed (const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress::escapeKey) { main.setPanelEditing (false); return true; }
        if (! editingControls() || selected == nullptr || selPanel == nullptr) return false;
        const int g = om::ControlLayout::grid;
        int dx = 0, dy = 0;
        if (k.getKeyCode() == juce::KeyPress::leftKey) dx = -g;
        else if (k.getKeyCode() == juce::KeyPress::rightKey) dx = g;
        else if (k.getKeyCode() == juce::KeyPress::upKey) dy = -g;
        else if (k.getKeyCode() == juce::KeyPress::downKey) dy = g;
        else if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey) { hideSelected(); return true; }
        else return false;
        auto b = selected->getBounds();
        if (k.getModifiers().isShiftDown()) b.setSize (juce::jmax (minSize, b.getWidth() + dx), juce::jmax (minSize, b.getHeight() + dy));
        else b.translate (dx, dy);
        commit (b);
        return true;
    }

private:
    static constexpr int minSize = 12;

    struct Hit
    {
        juce::Component* control = nullptr;
        juce::Component* panel = nullptr;
        juce::String kind;
    };

    static juce::String kindName (const juce::String& kind)
    {
        if (kind == "deck") return "Deck";
        if (kind == "mixer") return "Mixer";
        if (kind == "fx") return "Efectos por deck";
        if (kind == "library") return "Biblioteca";
        if (kind == "video") return "Video";
        if (kind == "topbar") return "Barra superior";
        if (kind == "automix") return "AutoMix";
        if (kind == "waveforms") return "Ondas";
        return kind;
    }

    /** Shown inside the main window (also in snapshots, which are not on the screen). */
    bool shownIn (const juce::Component* c) const
    {
        for (; c != nullptr && c != &main; c = c->getParentComponent())
            if (! c->isVisible()) return false;
        return c == &main;
    }

    juce::Rectangle<int> inEditor (juce::Component& c) const
    {
        return getLocalArea (&c, c.getLocalBounds());
    }

    juce::Rectangle<int> cornerOf (const Hit& h) const
    {
        const auto b = inEditor (*h.control);
        return { b.getRight() - 12, b.getBottom() - 12, 14, 14 };
    }

    /** The smallest visible control under the point, in any panel (decks, mixer, top bar…). */
    Hit controlAt (juce::Point<int> pMain) const
    {
        Hit best;
        int bestArea = std::numeric_limits<int>::max();
        const auto p = pMain - getPosition();
        for (const auto& r : om::ControlLayout::get().panels())
        {
            auto* panel = r.panel.getComponent();
            if (panel == nullptr || ! shownIn (panel)) continue;
            for (auto* c : om::ControlLayout::controlsOf (*panel))
            {
                if (! c->isVisible()) continue;
                const auto b = getLocalArea (c, c->getLocalBounds());
                const int area = b.getWidth() * b.getHeight();
                if (b.expanded (2).contains (p) && area < bestArea) { best = { c, panel, r.kind }; bestArea = area; }
            }
        }
        return best;
    }

    void paintControls (juce::Graphics& g)
    {
        g.fillAll (juce::Colours::black.withAlpha (0.18f));
        // Grid of the panel being edited.
        if (auto* panel = (selPanel != nullptr ? selPanel.getComponent() : hover.panel))
        {
            const auto pb = getLocalArea (panel, panel->getLocalBounds());
            g.setColour (accent().withAlpha (0.16f));
            for (int y = pb.getY(); y < pb.getBottom(); y += om::ControlLayout::grid)
                for (int x = pb.getX(); x < pb.getRight(); x += om::ControlLayout::grid)
                    g.fillRect (x, y, 1, 1);
            g.setColour (accent().withAlpha (0.5f));
            g.drawRect (pb, 1);
        }
        for (const auto& r : om::ControlLayout::get().panels())
        {
            auto* panel = r.panel.getComponent();
            if (panel == nullptr || ! shownIn (panel)) continue;
            for (auto* c : om::ControlLayout::controlsOf (*panel))
            {
                if (! c->isVisible()) continue;
                const auto b = getLocalArea (c, c->getLocalBounds()).toFloat();
                const bool sel = c == selected.getComponent(), hov = c == hover.control;
                g.setColour (sel ? accent() : hov ? colour (Col::textPrimary) : colour (Col::textTertiary).withAlpha (0.55f));
                g.drawRect (b, sel ? 2.0f : 1.0f);
                if (sel)
                {
                    g.fillRect (juce::Rectangle<float> (b.getRight() - 8.0f, b.getBottom() - 8.0f, 8.0f, 8.0f));
                    auto tag = juce::Rectangle<float> (b.getX(), b.getY() - 18.0f, 180.0f, 16.0f);
                    if (tag.getY() < 0) tag.setY (b.getBottom() + 2.0f);
                    const auto text = kindName (selKind) + " · " + om::ControlLayout::nameOf (*c) + "  "
                                      + juce::String (c->getWidth()) + "×" + juce::String (c->getHeight());
                    tag.setWidth (juce::jmin (320.0f, 14.0f + 6.5f * (float) text.length()));
                    g.setColour (accent());
                    g.fillRoundedRectangle (tag, 3.0f);
                    Text::draw (g, text, tag.reduced (6.0f, 0), font (Type::micro, Weight::bold), juce::Colours::white, juce::Justification::centredLeft);
                }
            }
        }
    }

    void controlDown (const juce::MouseEvent& e)
    {
        const auto hit = controlAt (e.getPosition() + getPosition());
        if (e.mods.isPopupMenu()) { controlMenu (hit, e.getPosition() + getPosition()); return; }
        selected = hit.control;
        selPanel = hit.panel;
        selKind = hit.kind;
        dragMode = 0;
        if (hit.control != nullptr)
        {
            startBounds = hit.control->getBounds();
            dragMode = cornerOf (hit).contains (e.getPosition()) ? 2 : 1;
        }
        repaint();
    }

    static int snap (int v) { return juce::roundToInt ((float) v / om::ControlLayout::grid) * om::ControlLayout::grid; }

    void controlDrag (const juce::MouseEvent& e)
    {
        if (dragMode == 0 || selected == nullptr || selPanel == nullptr) return;
        const int dx = e.getDistanceFromDragStartX(), dy = e.getDistanceFromDragStartY();
        auto b = startBounds;
        if (dragMode == 1)
            b.setPosition (snap (startBounds.getX() + dx), snap (startBounds.getY() + dy));
        else
            b.setSize (juce::jmax (minSize, snap (startBounds.getRight() + dx) - b.getX()),
                       juce::jmax (minSize, snap (startBounds.getBottom() + dy) - b.getY()));
        const auto area = selPanel->getLocalBounds();
        b = b.constrainedWithin (area);
        selected->setBounds (b);
        moved = true;
        repaint();
    }

    void controlUp (const juce::MouseEvent&)
    {
        if (moved && selected != nullptr) commit (selected->getBounds());
        moved = false;
        dragMode = 0;
    }

    /** Keeps the new place (as fractions of the panel) and lays everything out again (both decks). */
    void commit (juce::Rectangle<int> b)
    {
        if (selected == nullptr || selPanel == nullptr) return;
        const auto area = selPanel->getLocalBounds().toFloat();
        b = b.constrainedWithin (selPanel->getLocalBounds());
        om::ControlLayout::Override o;
        o.frac = { (float) b.getX() / area.getWidth(), (float) b.getY() / area.getHeight(),
                   (float) b.getWidth() / area.getWidth(), (float) b.getHeight() / area.getHeight() };
        om::ControlLayout::get().set (selKind, om::ControlLayout::idOf (*selPanel, *selected), o);
        relayout();
    }

    void relayout()
    {
        main.resized();
        for (const auto& r : om::ControlLayout::get().panels())
            if (auto* p = r.panel.getComponent()) p->resized();
        main.saveSettings();
        repaint();
    }

    void hideSelected()
    {
        if (selected == nullptr || selPanel == nullptr) return;
        om::ControlLayout::Override o;
        if (const auto* old = om::ControlLayout::get().find (selKind, om::ControlLayout::idOf (*selPanel, *selected))) o = *old;
        o.hidden = true;
        om::ControlLayout::get().set (selKind, om::ControlLayout::idOf (*selPanel, *selected), o);
        selected = nullptr;
        relayout();
    }

    void controlMenu (const Hit& hit, juce::Point<int> pMain)
    {
        juce::Component* panel = hit.panel;
        juce::String kind = hit.kind;
        if (panel == nullptr)
            for (const auto& r : om::ControlLayout::get().panels())
                if (auto* p = r.panel.getComponent(); p != nullptr && shownIn (p)
                    && getLocalArea (p, p->getLocalBounds()).contains (pMain - getPosition()))
                { panel = p; kind = r.kind; }
        if (panel == nullptr) return;

        juce::PopupMenu m;
        juce::Component::SafePointer<juce::Component> sp (panel);
        juce::Component::SafePointer<PanelEditor> self (this);
        if (hit.control != nullptr)
        {
            const auto id = om::ControlLayout::idOf (*panel, *hit.control);
            juce::Component::SafePointer<juce::Component> sc (hit.control);
            m.addSectionHeader (kindName (kind) + " · " + om::ControlLayout::nameOf (*hit.control));
            m.addItem ("Ocultar", [self, sc, sp, kind]
            {
                if (self == nullptr || sc == nullptr || sp == nullptr) return;
                self->selected = sc.getComponent(); self->selPanel = sp.getComponent(); self->selKind = kind;
                self->hideSelected();
            });
            m.addItem ("Volver a su lugar y tamaño"_u, om::ControlLayout::get().find (kind, id) != nullptr, false, [self, kind, id]
            {
                if (self == nullptr) return;
                om::ControlLayout::get().reset (kind, id);
                self->relayout();
            });
        }
        // Hidden controls of this panel: bring them back.
        juce::PopupMenu hidden;
        for (auto* c : om::ControlLayout::controlsOf (*panel))
        {
            const auto id = om::ControlLayout::idOf (*panel, *c);
            const auto* o = om::ControlLayout::get().find (kind, id);
            if (o == nullptr || ! o->hidden) continue;
            hidden.addItem (om::ControlLayout::nameOf (*c), [self, kind, id]
            {
                if (self == nullptr) return;
                auto ov = *om::ControlLayout::get().find (kind, id);
                ov.hidden = false;
                if (ov.frac.isEmpty()) om::ControlLayout::get().reset (kind, id);
                else om::ControlLayout::get().set (kind, id, ov);
                self->relayout();
            });
        }
        m.addSubMenu ("Mostrar un control oculto", hidden, hidden.getNumItems() > 0);
        m.addSeparator();
        m.addItem ("Restablecer todo el panel «"_u + kindName (kind) + "»"_u, om::ControlLayout::get().hasChanges (kind), false, [self, kind]
        {
            if (self == nullptr) return;
            om::ControlLayout::get().resetPanel (kind);
            self->relayout();
        });
        m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (juce::Rectangle<int> (1, 1) + (pMain + main.getScreenPosition())));
    }

    void paintPanels (juce::Graphics& g)
    {
        for (const auto& p : main.dockPlaced)
        {
            const auto b = (p.bounds - getPosition()).toFloat().reduced (3.0f);
            const bool dragged = dragging && p.panel == from;
            g.setColour (juce::Colours::black.withAlpha (dragged ? 0.75f : 0.55f));
            g.fillRoundedRectangle (b, Radius::lg);
            g.setColour (dragged ? accent() : colour (Col::textTertiary));
            g.drawRoundedRectangle (b, Radius::lg, dragged ? 2.0f : 1.0f);

            auto tag = b.withSizeKeepingCentre (juce::jmin (b.getWidth() - 8.0f, 220.0f), 44.0f);
            g.setColour (colour (Col::bgRaised));
            g.fillRoundedRectangle (tag, Radius::lg);
            Icons::draw (g, Icon::layout, tag.removeFromLeft (34.0f).withSizeKeepingCentre (14.0f, 14.0f), colour (Col::textSecondary));
            Text::draw (g, om::panelName (p.panel), tag.removeFromTop (24.0f).withTrimmedTop (4.0f), font (Type::label, Weight::bold),
                        colour (Col::textPrimary), juce::Justification::centredLeft);
            Text::draw (g, "Arrastrá para moverlo"_u, tag, font (Type::micro), colour (Col::textTertiary), juce::Justification::centredLeft);

            if (main.canClosePanel (p.panel))
            {
                const auto x = closeBox (p);
                g.setColour (colour (Col::bgRaised));
                g.fillEllipse (x);
                Icons::draw (g, Icon::close, x.reduced (6.0f), colour (Col::textPrimary));
            }
        }

        if (dragging && hasTarget)
        {
            auto t = (target.bounds - getPosition()).toFloat().reduced (3.0f);
            auto zoneArea = t;
            switch (zone)
            {
                case om::DockLayout::Zone::left:  zoneArea = t.removeFromLeft (t.getWidth() / 2); break;
                case om::DockLayout::Zone::right: zoneArea = t.removeFromRight (t.getWidth() / 2); break;
                case om::DockLayout::Zone::above: zoneArea = t.removeFromTop (t.getHeight() / 2); break;
                case om::DockLayout::Zone::below: zoneArea = t.removeFromBottom (t.getHeight() / 2); break;
                case om::DockLayout::Zone::swap:  break;
            }
            g.setColour (accent().withAlpha (0.28f));
            g.fillRoundedRectangle (zoneArea, Radius::lg);
            g.setColour (accent());
            g.drawRoundedRectangle (zoneArea, Radius::lg, 2.0f);
            Text::draw (g, zone == om::DockLayout::Zone::swap ? "Intercambiar"_u : "Poner acá"_u, zoneArea, font (Type::label, Weight::bold),
                        juce::Colours::white, juce::Justification::centred);
        }
    }

    juce::Rectangle<float> closeBox (const om::DockLayout::Placed& p) const
    {
        const auto b = (p.bounds - getPosition()).toFloat().reduced (3.0f);
        return { b.getRight() - 30.0f, b.getY() + 6.0f, 24.0f, 24.0f };
    }

    const om::DockLayout::Placed* panelAt (juce::Point<int> p) const
    {
        for (const auto& placed : main.dockPlaced)
            if (placed.bounds.contains (p)) return &placed;
        return nullptr;
    }

    MainComponent& main;
    Button done { "Listo" };
    Segmented mode { { "PANELES", "CONTROLES" } };
    bool pressed = false, dragging = false, hasTarget = false;
    om::PanelId from = om::PanelId::library;
    om::DockLayout::Placed target { om::PanelId::library, {} };
    om::DockLayout::Zone zone = om::DockLayout::Zone::swap;

    Hit hover;
    juce::Component::SafePointer<juce::Component> selected, selPanel;
    juce::String selKind;
    juce::Rectangle<int> startBounds;
    int dragMode = 0;                       // 1 move, 2 resize
    bool moved = false;
};

bool* MainComponent::panelVisibility (om::PanelId p)
{
    switch (p)
    {
        case om::PanelId::waveforms: return &showWaveforms;
        case om::PanelId::mixer:     return &showMixer;
        case om::PanelId::deckFx:    return &showDeckFx;
        case om::PanelId::library:   return &showLibrary;
        case om::PanelId::automix:   return &automixOpen;
        case om::PanelId::deckLeft: case om::PanelId::deckRight: case om::PanelId::count: break;
    }
    return nullptr;     // the decks are always there
}

bool MainComponent::closePanel (om::PanelId p)
{
    auto* v = panelVisibility (p);
    if (v == nullptr) return false;
    *v = false;
    resized();
    saveSettings();
    return true;
}

juce::String MainComponent::arrangementKey() const
{
    if (activeCustom >= 0 && activeCustom < (int) customDocks.size())
        return "mía:" + customDocks[(size_t) activeCustom].name;
    return om::viewLayoutNames[(size_t) current.layout];
}

void MainComponent::editControlsForSnapshot()
{
    setPanelEditing (true);
    panelEditor->setControlsMode();
}

void MainComponent::moveControlForSnapshot (const juce::String& spec)
{
    auto p = juce::StringArray::fromTokens (spec, ":", "");
    if (p.size() < 7) return;
    om::ControlLayout::get().setArrangement (arrangementKey());
    om::ControlLayout::Override o;
    o.frac = { p[2].getFloatValue(), p[3].getFloatValue(), p[4].getFloatValue(), p[5].getFloatValue() };
    o.hidden = p[6].getIntValue() != 0;
    om::ControlLayout::get().set (p[0], p[1], o);
    resized();
    for (const auto& r : om::ControlLayout::get().panels())
        if (auto* c = r.panel.getComponent()) c->resized();
}

/** VENTANAS: like Premiere's Window menu — every panel with a tick (shown docked where it was, or
    hidden), the arrangements, and the editor. */
void MainComponent::showWindowsMenu (juce::Component& button)
{
    juce::PopupMenu menu;
    juce::Component::SafePointer<MainComponent> safe (this);
    menu.addSectionHeader ("Paneles"_u);
    for (auto p : { om::PanelId::deckLeft, om::PanelId::deckRight, om::PanelId::mixer, om::PanelId::waveforms,
                    om::PanelId::deckFx, om::PanelId::library, om::PanelId::automix })
    {
        auto* v = panelVisibility (p);
        const bool fxAvailable = p != om::PanelId::deckFx || current.layout != ViewLayout::openMix || fxMode == 1;
        menu.addItem (om::panelName (p), v != nullptr && fxAvailable, v == nullptr || *v, [safe, p]
        {
            if (auto* self = safe.getComponent())
                if (auto* vis = self->panelVisibility (p))
                {
                    *vis = ! *vis;
                    self->resized();
                    self->saveSettings();
                }
        });
    }
    menu.addItem ("Video", true, showVideo, [safe]
    {
        if (auto* self = safe.getComponent()) { self->showVideo = ! self->showVideo; self->resized(); self->saveSettings(); }
    });
    menu.addSeparator();
    menu.addItem (panelEditor != nullptr ? "Salir del modo editor"_u : "Modo editor: mover y acoplar paneles…"_u,
                  [safe] { if (auto* self = safe.getComponent()) self->setPanelEditing (self->panelEditor == nullptr); });
    menu.addItem ("Modo editor: mover y cambiar el tamaño de cada control…"_u, [safe]
    {
        if (auto* self = safe.getComponent()) { self->setPanelEditing (true); self->panelEditor->setControlsMode(); }
    });
    menu.addSeparator();
    menu.addItem ("Guardar disposición como…"_u, [safe] { if (auto* self = safe.getComponent()) self->saveCustomDock(); });
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&button));
}

void MainComponent::setPanelEditing (bool on)
{
    if (on == (panelEditor != nullptr)) return;
    if (on)
    {
        panelEditor = std::make_unique<PanelEditor> (*this);
        addAndMakeVisible (*panelEditor);
        resized();
        panelEditor->grabKeyboardFocus();
    }
    else
    {
        panelEditor = nullptr;
        resized();
        grabKeyboardFocus();
    }
}

om::DockLayout::Host MainComponent::dockHost()
{
    const auto view = current.layout;
    const bool nativeView = view == ViewLayout::openMix;
    const bool compact = getHeight() < 780;
    const bool clubEffects = nativeView && fxMode == 0;
    const int width = getWidth();
    // VirtualDJ: the effects are inside each deck (FX rows) when the decks are wide enough for them.
    const bool deckFxRow = showDeckFx && (! nativeView || fxMode == 1) && ! (view == ViewLayout::virtualDj && width >= vdjDeckFxWidth && ! showVideo);
    // The OpenMix view's mixer keeps the master picture in its centre column: it needs less extra width,
    // so the decks keep room for their own (bigger) pictures.
    const int videoW = showVideo && showMixer ? (view == ViewLayout::virtualDj ? juce::jlimit (0, 340, width * 42 / 100 - 420)
                                                                                : juce::jlimit (0, 300, (width - 1100) / 2 + 150)) : 0;

    om::DockLayout::Host h;
    h.visible = [=] (om::PanelId p)
    {
        switch (p)
        {
            case om::PanelId::waveforms: return showWaveforms && view != ViewLayout::traktor;   // Traktor: inside each deck
            case om::PanelId::mixer:     return showMixer;
            case om::PanelId::deckFx:    return deckFxRow;
            case om::PanelId::library:   return showLibrary;
            case om::PanelId::automix:   return automixOpen;
            case om::PanelId::deckLeft:
            case om::PanelId::deckRight: return true;
            case om::PanelId::count:     break;
        }
        return false;
    };
    h.minimum = [=] (om::PanelId p) -> juce::Point<int>
    {
        switch (p)
        {
            case om::PanelId::waveforms: return { 200, 2 * 34 + 1 + WaveformStrip::phaseBarHeight };
            case om::PanelId::deckLeft:
            case om::PanelId::deckRight:
                // VIDEO in the OpenMix view: the deck's picture and pads come before the library on short screens
                // (the library keeps its minimum).
                if (view == ViewLayout::virtualDj && showVideo)
                    return { 300, juce::jlimit (250, 420, getHeight() - Size::topBar - 84 - 60 - 150 - 24) };
                return { 300, view == ViewLayout::traktor ? 330 : view == ViewLayout::virtualDj && width >= vdjDeckFxWidth ? 250 : 400 };   // room for the platter
            case om::PanelId::mixer:     return { (clubEffects ? 330 : 260) + videoW, 330 };
            case om::PanelId::deckFx:    return { 560, compact ? 56 : 60 };       // one effect per deck still readable
            case om::PanelId::library:   return { 320, compact ? 110 : 140 };
            case om::PanelId::automix:   return { 260, 110 };
            case om::PanelId::count:     break;
        }
        return {};
    };
    h.natural = [=] (om::PanelId p, bool alongWidth) -> int
    {
        switch (p)
        {
            case om::PanelId::waveforms:
                return alongWidth ? 0 : juce::jlimit (Workspace::minLane, Workspace::maxLane, current.laneHeight) * 2 + 1 + WaveformStrip::phaseBarHeight;
            case om::PanelId::mixer:
                return ! alongWidth ? 0 : (! clubEffects ? juce::jlimit (268, 340, juce::roundToInt ((float) width * 0.22f))
                                                         : juce::jlimit (330, 420, juce::roundToInt ((float) width * 0.27f))) + videoW;
            case om::PanelId::deckFx:  return alongWidth ? 0 : (nativeView ? (compact ? 60 : 70) : 62);
            case om::PanelId::automix: return alongWidth ? juce::jlimit (300, 400, width / 4) : 0;
            case om::PanelId::deckLeft:
            case om::PanelId::deckRight:
            case om::PanelId::library:
            case om::PanelId::count:     break;
        }
        return 0;
    };
    return h;
}

juce::Component* MainComponent::panelComponent (om::PanelId p)
{
    switch (p)
    {
        case om::PanelId::waveforms: return &waveforms;
        case om::PanelId::deckLeft:  return &sideView (0);
        case om::PanelId::deckRight: return &sideView (1);
        case om::PanelId::mixer:     return &mixer;
        case om::PanelId::deckFx:    return &fxPanel;
        case om::PanelId::library:   return &libraryView;
        case om::PanelId::automix:   return &automixPanel;
        case om::PanelId::count:     break;
    }
    return nullptr;
}

void MainComponent::resized()
{
    om::ControlLayout::get().setArrangement (arrangementKey());
    auto r = getLocalBounds();
    settingsPanel.setBounds (r);
    if (feedback != nullptr) feedback->setBounds (r);
    if (notice != nullptr) notice->setBounds (r);

    topBar.setBounds (r.removeFromTop (Size::topBar));

    const auto view = current.layout;
    const bool nativeView = view == ViewLayout::openMix;
    const bool clubEffects = nativeView && fxMode == 0;
    topBar.setFxModeVisible (nativeView);
    mixer.setShowBeatFx (clubEffects);
    mixer.setCentreView (showVideo ? &videoMonitor : nullptr);
    mixer.setVirtualDjStyle (view == ViewLayout::virtualDj);
    mixer.setVideoOn (showVideo);
    videoMonitor.setVideoMode (showVideo);
    for (auto* d : { &deckA, &deckB, &deckC, &deckD }) d->setVideoMode (showVideo);
    topBar.setVideoState (showVideo, videoMonitor.isOutputOpen());
    shownDecks = { engine.visibleDeck (0), engine.visibleDeck (1) };

    // Panels: the active arrangement places each one; the handles between them resize.
    const auto host = dockHost();
    om::DockLayout::layout (activeDock(), r, host, dockPlaced, dockHandles);

    for (int d = 0; d < AudioEngine::numDecks; ++d) viewFor (d).setVisible (false);
    for (auto* c : std::initializer_list<juce::Component*> { &waveforms, &mixer, &fxPanel, &libraryView, &automixPanel })
        c->setVisible (false);
    for (const auto& p : dockPlaced)
    {
        if (p.panel == om::PanelId::deckLeft || p.panel == om::PanelId::deckRight)
        {
            const int side = p.panel == om::PanelId::deckLeft ? 0 : 1;
            for (int d = side; d < AudioEngine::numDecks; d += 2)
            {
                viewFor (d).setBounds (p.bounds);
                viewFor (d).setVisible (engine.isVisible (d));
            }
            continue;
        }
        if (auto* c = panelComponent (p.panel))
        {
            c->setBounds (p.bounds);
            c->setVisible (true);
        }
    }

    // The clock in the top bar sits over the mixer's centre.
    topBar.setClockCentre (mixer.isVisible() ? mixer.getBounds().getCentreX() - topBar.getX() : -1);

    // Waveforms: two lanes share the panel's height.
    if (waveforms.isVisible())
        waveforms.setLaneHeight (juce::jmax (20, (waveforms.getHeight() - 1 - WaveformStrip::phaseBarHeight) / 2));

    // 3 FX: aligned with the decks when the row spans decks and mixer.
    if (fxPanel.isVisible())
    {
        const int span = sideView (0).getWidth() + mixer.getWidth() + sideView (1).getWidth() + 2 * om::DockLayout::gutter;
        // VIDEO in the OpenMix view: the effects left the decks, so the row shows all three per deck (3 FX).
        fxPanel.setPresentation (showVideo && view == ViewLayout::virtualDj ? ViewLayout::openMix : view, mixer.isVisible() && std::abs (fxPanel.getWidth() - span) < 4 ? mixer.getWidth() + 2 * om::DockLayout::gutter : 0);
    }

    // Handles between panels: one divider each, all alike.
    while (handleViews.size() < dockHandles.size())
    {
        const size_t i = handleViews.size();
        handleViews.push_back (std::make_unique<Splitter> (false));
        auto* hv = handleViews.back().get();
        hv->onDrag = [this, i] (int delta)
        {
            if (i < dockHandles.size()) { om::DockLayout::drag (dockHandles[i], delta, dockHost()); resized(); }
        };
        hv->onReset = [this, i] { if (i < dockHandles.size()) { om::DockLayout::reset (dockHandles[i]); resized(); } };
        hv->onDragEnd = [this] { if (settings != nullptr) saveSettings(); };
        addChildComponent (hv);
    }
    for (size_t i = 0; i < handleViews.size(); ++i)
    {
        auto& hv = *handleViews[i];
        const bool used = i < dockHandles.size();
        hv.setVisible (used);
        if (! used) continue;
        hv.setVertical (dockHandles[i].vertical);
        hv.setBounds (dockHandles[i].bounds);
        hv.toFront (false);
    }
    if (panelEditor != nullptr) { panelEditor->setBounds (getLocalBounds()); panelEditor->toFront (false); }
    if (settingsPanel.isVisible()) settingsPanel.toFront (false);
    if (feedback != nullptr) feedback->toFront (false);

    for (auto* d : { &deckA, &deckB, &deckC, &deckD })
        configureDeck (*d);
}

void MainComponent::configureDeck (om::DeckView& d)
{
    // Jogs only when the deck can host one without crushing pads and info.
    const auto view = current.layout;
    const int w = d.getWidth(), h = d.getHeight();
    const bool wantsJog = (view == ViewLayout::openMix && w >= (showVideo ? 340 : 360) && h >= (w < 440 ? 460 : 355))
                       || (view == ViewLayout::serato && w >= (showVideo ? 340 : 440))
                       || ((view == ViewLayout::virtualDj || view == ViewLayout::rekordbox) && w >= 370);
    // VirtualDJ: the three effects inside the deck when the effects row is not shown.
    const bool deckFx = view == ViewLayout::virtualDj && (showVideo || ! fxPanel.isVisible()) && w >= (showVideo ? 330 : 440);
    d.setDense (h < 360);
    d.setDeckFx (deckFx);
    d.setViewLayout (view, view == ViewLayout::traktor && showWaveforms);
    d.setShowJog (deckFx || (wantsJog && h >= 355));
}

void MainComponent::panelSweepForSnapshot (const juce::File& dir)
{
    // Every panel at many sizes, from its minimum to very large, one contact sheet per panel and view.
    dir.createDirectory();
    using Sizes = std::vector<juce::Point<int>>;
    auto sheet = [&] (const juce::String& name, juce::Component& c, const Sizes& sizes, std::function<void()> after)
    {
        const int cols = 4, pad = 24, label = 22;
        std::vector<juce::Image> shots;
        int cellW = 0, cellH = 0;
        for (auto sz : sizes)
        {
            c.setBounds (0, 0, sz.x, sz.y);
            if (after) after();
            c.setVisible (true);
            shots.push_back (c.createComponentSnapshot (c.getLocalBounds(), true, 1.0f));
            cellW = juce::jmax (cellW, sz.x);
            cellH = juce::jmax (cellH, sz.y);
        }
        const int rows = ((int) shots.size() + cols - 1) / cols;
        const int perRow = juce::jmin (cols, (int) shots.size());
        // Pack row by row with each tile at its own size.
        std::vector<int> rowH ((size_t) rows, 0), rowW ((size_t) rows, 0);
        for (size_t i = 0; i < shots.size(); ++i)
        {
            rowH[i / cols] = juce::jmax (rowH[i / cols], sizes[i].y);
            rowW[i / cols] += sizes[i].x + pad;
        }
        int W = pad, H = pad;
        for (int r = 0; r < rows; ++r) { W = juce::jmax (W, rowW[(size_t) r] + pad); H += rowH[(size_t) r] + label + pad; }
        juce::ignoreUnused (perRow, cellW, cellH);
        juce::Image img (juce::Image::ARGB, W, H, true);
        juce::Graphics g (img);
        g.fillAll (juce::Colour (0xff3a3f4a));
        int y = pad;
        for (int r = 0; r < rows; ++r)
        {
            int x = pad;
            for (size_t i = (size_t) r * cols; i < juce::jmin (shots.size(), (size_t) (r + 1) * cols); ++i)
            {
                g.setColour (juce::Colours::white);
                g.setFont (16.0f);
                g.drawText (juce::String (sizes[i].x) + " x " + juce::String (sizes[i].y), x, y, sizes[i].x, label, juce::Justification::centredLeft);
                g.drawImageAt (shots[i], x, y + label);
                g.setColour (juce::Colours::yellow.withAlpha (0.6f));
                g.drawRect (x - 1, y + label - 1, sizes[i].x + 2, sizes[i].y + 2);
                x += sizes[i].x + pad;
            }
            y += rowH[(size_t) r] + label + pad;
        }
        const auto f = dir.getChildFile (name + ".png");
        f.deleteFile();
        juce::FileOutputStream out (f);
        juce::PNGImageFormat().writeImageToStream (img, out);
    };

    const Sizes deckSizes { { 300, 400 }, { 360, 400 }, { 440, 360 }, { 520, 420 },
                            { 380, 520 }, { 620, 520 }, { 820, 600 }, { 1100, 760 } };
    const Sizes mixerSizes { { 260, 330 }, { 300, 330 }, { 340, 420 }, { 420, 460 },
                             { 300, 600 }, { 520, 560 }, { 640, 760 } };
    const Sizes fxSizes { { 560, 56 }, { 520, 60 }, { 900, 70 }, { 1400, 70 }, { 700, 110 }, { 1800, 90 } };
    const Sizes libSizes { { 320, 140 }, { 480, 240 }, { 800, 320 }, { 1400, 500 } };
    const Sizes waveSizes { { 200, 85 }, { 420, 100 }, { 900, 180 }, { 1400, 320 } };
    const Sizes autoSizes { { 260, 110 }, { 320, 300 }, { 420, 560 } };

    const auto savedLayout = current.layout;
    const int savedFx = fxMode;
    for (int v = 0; v < (int) om::viewLayoutNames.size(); ++v)
    {
        current.layout = (ViewLayout) v;
        resized();
        const juce::String vn = juce::String (v) + "-" + juce::String (om::viewLayoutNames[(size_t) v]).replaceCharacters (" ", "_");
        sheet ("deck-" + vn, deckA, deckSizes, [this] { configureDeck (deckA); });
        if (v == 0)
        {
            for (int m = 0; m < 2; ++m)
            {
                setFxMode (m);
                mixer.setShowBeatFx (m == 0);
                sheet (juce::String ("mixer-") + (m == 0 ? "beatfx" : "3fx"), mixer, mixerSizes, {});
                if (m == 1) sheet ("fx-" + vn, fxPanel, fxSizes, [this, v] { fxPanel.setPresentation ((ViewLayout) v, 0); });
            }
        }
        else
            sheet ("fx-" + vn, fxPanel, fxSizes, [this, v] { fxPanel.setPresentation ((ViewLayout) v, 0); });
    }
    current.layout = ViewLayout::openMix;
    resized();
    sheet ("library", libraryView, libSizes, {});
    sheet ("waveforms", waveforms, waveSizes, [this] { waveforms.setLaneHeight (juce::jmax (20, (waveforms.getHeight() - 1 - om::WaveformStrip::phaseBarHeight) / 2)); });
    sheet ("automix", automixPanel, autoSizes, {});
    sheet ("topbar", topBar, { { 1334, Size::topBar }, { 1600, Size::topBar }, { 2000, Size::topBar } }, {});
    current.layout = savedLayout;
    setFxMode (savedFx);
    resized();
}

//==============================================================================
void MainComponent::prepareSnapshot (const juce::File& a, const juce::File& b, std::function<void()> done,
                                     const juce::String& devicePlaylist)
{
    if (devicePlaylist.isNotEmpty())
    {
        // Wait for the USB export to be parsed, then open the requested playlist.
        auto attempts = std::make_shared<int> (0);
        auto self = juce::Component::SafePointer<MainComponent> (this);
        std::function<void()> poll;
        auto pollPtr = std::make_shared<std::function<void()>>();
        *pollPtr = [self, attempts, devicePlaylist, a, b, done, pollPtr]
        {
            if (self == nullptr) return;
            if (self->devices.devices().empty() && ++(*attempts) < 50)
            {
                juce::Timer::callAfterDelay (100, *pollPtr);
                return;
            }
            if (! self->devices.devices().empty())
            {
                const auto& ex = *self->devices.devices()[0]->ex;
                int pid = -1;
                for (auto& p : ex.playlists)
                    if (p.name.containsIgnoreCase (devicePlaylist)) { pid = p.id; break; }
                self->libraryView.selectSource ({ LibraryView::Source::Kind::device, 0, {}, pid });
            }
            self->prepareSnapshot (a, b, done);
        };
        (*pollPtr)();
        return;
    }


    auto pending = std::make_shared<int> (0);
    auto finish = [this, pending, done]
    {
        if (--(*pending) > 0) return;
        for (int i = 0; i < 2; ++i)
            if (engine.deck (i).hasTrack())
                engine.deck (i).seek (juce::jmin (64.0, engine.deck (i).getLength() * 0.3));
        resized();
        frame();
        juce::Timer::callAfterDelay (250, [this, done] { frame(); done(); });
    };

    const juce::File files[2] = { a, b };
    for (int i = 0; i < 2; ++i)
        if (files[i].existsAsFile())
            ++(*pending);

    if (*pending == 0)
    {
        ++(*pending);
        finish();
        return;
    }

    for (int i = 0; i < 2; ++i)
        if (files[i].existsAsFile())
        {
            auto t = library.addFile (files[i]);
            TrackMeta meta;
            if (t != nullptr) { meta.title = t->displayTitle(); meta.artist = t->artist; meta.key = t->key; }
            engine.loadTrack (i, files[i], meta, [finish] (bool, const juce::String&) { finish(); });
        }
}
