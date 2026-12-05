#pragma once
#include <set>

#include "Engine/AudioEngine.h"
#include "Library/Library.h"
#include "UI/Workspace.h"
#include "UI/DockLayout.h"
#include "UI/Views/TopBar.h"
#include "UI/Views/WaveformViews.h"
#include "UI/Views/DeckView.h"
#include "UI/Views/MixerView.h"
#include "UI/Views/FxPanel.h"
#include "UI/Views/LibraryView.h"
#include "UI/Views/SettingsPanel.h"
#include "Control/Actions.h"
#include "Control/MidiEngine.h"
#include "Control/ControllerLibrary.h"
#include "Control/ControllerScreens.h"
#include "Common/Updater.h"
#include "Control/KeyboardControl.h"
#include "Control/AutoMix.h"
#include "UI/Views/AutoMixPanel.h"
#include "UI/Views/VideoMonitor.h"
#include "Engine/VideoMixer.h"
#include "UI/Views/FeedbackCard.h"
#include "UI/Views/NoticeCard.h"
#include "Common/Performance.h"
#include "Library/VolumeCueStore.h"

/** Main screen: top bar · stacked waveforms · [deck 1 | mixer | deck 2] · library.
    One fixed arrangement; only its sizes are adjustable (and persisted). Adapts to the window size. */
class MainComponent : public juce::Component,
                      public juce::DragAndDropContainer,
                      private juce::ChangeListener,
                      private juce::Timer
{
public:
    explicit MainComponent (bool snapshotMode = false);
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

    /** Verification helper (--snapshot): load files, then call back. */
    /** Snapshot mode: advance both decks' pad pages . */
    /** Goodbye card now and then (2nd close, then every 8th) unless turned off. True if shown: `quit`
        runs when the user is done. */
    bool offerFeedbackBeforeQuit (std::function<void()> quit);
    /** Closing never happens by accident (a stray click on the red button in the middle of a set):
        asks first, then runs quit. A second request while asking is ignored. */
    void confirmQuit (std::function<void()> quit);
    void showFeedback (om::FeedbackCard::Kind, std::function<void()> after = {});
    void showFeedbackForSnapshot (bool goodbye)    { showFeedback (goodbye ? om::FeedbackCard::Kind::goodbye : om::FeedbackCard::Kind::report); }
    /** Snapshots: the notice card ("update", "download" or "scan") with sample content, frozen mid-animation. */
    void showNoticeForSnapshot (const juce::String& kind, double atSeconds);
    std::unique_ptr<juce::Component> gridEditorForSnapshot() { return deckA.makeGridEditor(); }
    void showAutoMixForSnapshot()                 { automixOpen = true; automix.add (libraryView.visibleTracks()); resized(); frame(); }
    void setMixerTabForSnapshot (int t)            { mixer.setVdjTabForSnapshot (t); }
    void setViewForSnapshot (int value)           { current.layout = (om::ViewLayout) juce::jlimit (0, (int) om::viewLayoutNames.size() - 1, value); resized(); }
    void setFxModeForSnapshot (int m)             { setFxMode (m); }
    void showVideoForSnapshot (const juce::StringArray& clips)
    {
        showVideo = true;
        videoMonitor.setForceActive (true);
        for (int i = 0; i < clips.size(); ++i) videoMixer.loadClip (i / om::VideoMixer::numPads, i % om::VideoMixer::numPads, juce::File (clips[i]));
        resized();
    }
    void triggerClipForSnapshot (int layer, int pad)  { videoMixer.trigger (layer, pad); }
    void showPadPageForSnapshot (int pages)       // 100 + page: that page directly (also the ones off the rows)
    {
        if (pages >= 100) { deckA.showPadPage (pages - 100); deckB.showPadPage (pages - 100); return; }
        for (int i = 0; i < pages; ++i) { deckA.nextPadPage(); deckB.nextPadPage(); }
    }
    /** Snapshot mode: open a settings section (and controllers tab) for the picture. */
    void showSettingsForSnapshot (int section, int tab)
    {
        if (section == om::SettingsPanel::controllers && tab == 0 && midi == nullptr)
            midi = std::make_unique<om::MidiEngine> (actions);       // the MIDI page needs the engine (no devices touched)
        settingsPanel.setControllers (midi.get(), &actions, &keyboard);
        settingsPanel.setBounds (getLocalBounds());
        settingsPanel.show (section);
        if (section == om::SettingsPanel::controllers) settingsPanel.showControllerTab (tab);
    }
    void searchSettingsForSnapshot (const juce::String& t) { settingsPanel.searchForSnapshot (t); }
    void openMappingWizardForSnapshot()          { settingsPanel.openMappingWizard(); }
    void openMapAssistantForSnapshot (const juce::StringArray& p) { settingsPanel.openMapAssistant (p); }
    void prepareSnapshot (const juce::File& a, const juce::File& b, std::function<void()> done,
                          const juce::String& devicePlaylist = {});

private:
    class Splitter;

    void frame();
    /** Measures the computer in the background and picks a performance profile (first launch, or asked). */
    void scanComputer (bool firstTime);
    /** Sets the profile and the defaults that go with it (stems on load, analysis). */
    void applyPerformanceProfile (int profile);
    void timerCallback() override;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void controllersChanged();

    void loadToDeck (const om::TrackPtr&, int deck);
    void reanalyse (const std::vector<om::TrackPtr>&);
    void loadFileToDeck (const juce::File&, int deck);
    void addFolder();
    void toggleRecord();

    void applyLayout();
    void loadSettings();
    bool settingsReady = false;                  // loadSettings() finished: saving is allowed
    void saveSettings();

    const bool snapshotMode;
    std::unique_ptr<juce::PropertiesFile> settings;

    om::AudioEngine engine;
    om::Library library { engine.getFormatManager() };
    om::DeviceMonitor devices;
    om::VolumeCueStore cueStore;      // cues that travel with external drives (<drive>/.OpenMix)

    om::TopBar topBar { engine };
    om::WaveformStrip waveforms { engine };
    om::DeckView deckA { engine, 0 }, deckB { engine, 1 }, deckC { engine, 2 }, deckD { engine, 3 };
    om::DeckView& viewFor (int d)                 { return d == 1 ? deckB : d == 2 ? deckC : d == 3 ? deckD : deckA; }
    om::DeckView& sideView (int side)             { return viewFor (engine.visibleDeck (side)); }
    std::pair<int, int> shownDecks { 0, 1 };      // decks laid out on screen last time
    juce::StringArray noteShown;                  // one-time notices this session
    om::MixerView mixer { engine };
    om::FxPanel fxPanel { engine };          // 3 FX workspace: three effects per deck above the decks
    int fxMode = 0;                          // 0 BEAT FX · 1 3 FX
    void setFxMode (int);
    void showViewMenu (juce::Component&);
    void zoomWaveforms (double factor);
    static constexpr int vdjDeckFxWidth = 1200;          // VirtualDJ view: from this window width the effects go inside the decks
    bool showWaveforms = true, showMixer = true, showLibrary = true, showDeckFx = true, showVideo = false;
    om::VideoMixer videoMixer { engine };
    om::VideoMonitor videoMonitor { videoMixer, engine };   // VIDEO: master picture between the mixer channels
    om::GoogleDrive drive;
    std::set<juce::String> driveRetried;     // Drive songs being fetched again after they did not open                   // Google Drive folders as a music source (songs played from temporary copies)
    om::LibraryView libraryView { library, engine, devices };
    void cleanDriveCache (bool all);         // temporary copies of Drive songs no deck has loaded
    // Panels (Premiere/OBS style): the arrangement is a tree of rows and columns; each built-in view
    // has its own (as the user resized it), and the user can save arrangements of their own.
    struct CustomDock { juce::String name; om::ViewLayout base = om::ViewLayout::openMix; om::DockNode tree; };
    std::array<om::DockNode, om::viewLayoutNames.size()> presetDocks;
    std::vector<CustomDock> customDocks;
    int activeCustom = -1;                       // −1: the built-in arrangement of current.layout
    om::DockNode videoDock;                      // the OpenMix view with VIDEO on has its own arrangement
    bool usesVideoDock() const                   { return activeCustom < 0 && showVideo && current.layout == om::ViewLayout::virtualDj; }
    om::DockNode& activeDock()                   { return activeCustom >= 0 ? customDocks[(size_t) activeCustom].tree
                                                        : usesVideoDock() ? videoDock : presetDocks[(size_t) current.layout]; }
    om::DockLayout::Host dockHost();
    std::vector<om::DockLayout::Placed> dockPlaced;
    std::vector<om::DockLayout::Handle> dockHandles;
    std::vector<std::unique_ptr<Splitter>> handleViews;
    juce::Component* panelComponent (om::PanelId);
    class PanelEditor;
    std::unique_ptr<PanelEditor> panelEditor;    // Vista › Editar paneles: drag a panel onto another
    void setPanelEditing (bool);
    void showWindowsMenu (juce::Component&);
    bool* panelVisibility (om::PanelId);
    bool canClosePanel (om::PanelId p)            { return panelVisibility (p) != nullptr; }
    bool closePanel (om::PanelId);
    juce::String arrangementKey() const;
    void saveCustomDock();
    juce::var docksToVar() const;
    void docksFromVar (const juce::var&);
public:
    void editPanelsForSnapshot()                 { setPanelEditing (true); }
    void editControlsForSnapshot();
    void panelSweepForSnapshot (const juce::File& dir);
    void configureDeck (om::DeckView&);
    void moveControlForSnapshot (const juce::String& spec);
    void movePanelForSnapshot (int what, int target, int zone)
    {
        om::DockLayout::move (activeDock(), (om::PanelId) what, (om::PanelId) target, (om::DockLayout::Zone) zone);
        resized();
    }
private:
    om::Actions actions { engine, { [this] (int d) { loadToDeck (libraryView.selectedTrack(), d); },
                                    [this] (int delta) { libraryView.moveSelection (delta); },
                                    [this] { toggleRecord(); },
                                    [this] (int d, int pad, float velocity, bool shifted) { viewFor (d).externalPad (pad, velocity, shifted); },
                                    [this] (int d) { viewFor (d).nextPadPage(); },
                                    [this] (int d, int pad) { return viewFor (d).padLed (pad); },
                                    [this] { automix.setRunning (! automix.isRunning()); },
                                    [this] { libraryView.browseFocusToggle(); },
                                    [this] (int d, int page, const juce::String& note)
                                    {
                                        if (page >= 0) viewFor (d).showPadPage (page);
                                        if (note.isNotEmpty()) viewFor (d).showMessage (note, false);
                                    },
                                    [this] { return libraryView.isBrowsingSidebar(); },
                                    [this] (bool folders) { libraryView.setBrowsingSidebar (folders); },
                                    [this] (int dir) { zoomWaveforms (dir > 0 ? 0.5 : 2.0); },
                                    [this] { if (auto t = libraryView.selectedTrack()) automix.add ({ t }); },
                                    [this] (int d, int page) { return viewFor (d).isPadPage (page); },
                                    [this] (int d, int pad)
                                    {
                                        const auto& view = viewFor (d);
                                        return view.padColour (pad, view.padLed (pad));
                                    },
                                    [this] { libraryView.toggleFolder(); } } };
    om::KeyboardControl keyboard { actions };
    om::AutoMix automix { engine, { [this] (const om::TrackPtr& t, int d) { loadToDeck (t, d); } } };
    om::AutoMixPanel automixPanel { automix, engine,
        { [this] { return libraryView.selectedTracks(); },
          [this] { return libraryView.visibleTracks(); },
          [this] (const juce::String& path) { auto t = library.find (path); return t != nullptr ? t : library.addFile (juce::File (path)); },
          [this] { automixOpen = false; resized(); } } };
    bool automixOpen = false;
    std::unique_ptr<om::FeedbackCard> feedback;
    std::unique_ptr<om::NoticeCard> notice;
    om::NoticeCard& showNotice();                  // a fresh card over the window
    void closeNotice();
    void showUpdateNotice (const juce::String& version, const juce::String& notes, juce::int64 bytes);
    void showScanNotice (const om::Performance::Scan&);
    std::unique_ptr<om::MidiEngine> midi;     // not created in snapshot mode (no device access)
    std::unique_ptr<om::ControllerLibrary> controllerLib;   // plug and play: finds and installs mappings
    std::unique_ptr<om::ControllerScreens> controllerScreens;  // screens on the controller (Denon MCX8000)
    om::Updater updater;
    void updaterChanged();
    om::SettingsPanel settingsPanel { engine, library };
    juce::TooltipWindow tooltips { this, 600 };

    om::Workspace current;   // sizes of the single layout

    std::array<bool, om::AudioEngine::numDecks> playNoted {};
    std::array<const void*, om::AudioEngine::numDecks> trackSeen {};
    std::unique_ptr<juce::FileChooser> chooser;
    std::unique_ptr<juce::VBlankAttachment> vblank;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};
