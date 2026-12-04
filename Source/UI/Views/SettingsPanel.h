#pragma once

#include "../Components/Controls.h"
#include "../Workspace.h"
#include "../../Engine/AudioEngine.h"
#include "../../Library/Library.h"
#include "../../Control/MidiEngine.h"
#include "../../Control/ControllerLibrary.h"
#include "MappingWizardView.h"
#include "MapAssistantView.h"
#include "../../Control/KeyboardControl.h"
#include "KeyboardMapView.h"
#include "AudioSettingsView.h"
#include "SettingsRows.h"
#include <juce_audio_utils/juce_audio_utils.h>

namespace om
{

/** In-window settings sheet (no extra OS windows). A search field and the sections on the left; each
    section is a page of cards with one row per setting (title, explanation, control). Audio and
    Controladores keep their own views under the same heading. */
class SettingsPanel : public juce::Component, private juce::Timer
{
public:
    enum Section { general = 0, audio, sound, stems, appearance, controllers, info, help, numSections };

    SettingsPanel (AudioEngine&, Library&);
    ~SettingsPanel() override;

    void show (int section);
    void showControllerTab (int tab)               { ctrlTab.setSelected (tab); setSection (controllers); }
    /** Snapshots: open the mapping wizard. */
    void openMappingWizard()                       { if (wizardBtn.onClick) wizardBtn.onClick(); }
    /** Snapshots: the "write it" assistant with these phrases already sent. */
    void openMapAssistant (const juce::StringArray& phrases = {})
    {
        if (aiBtn.onClick) aiBtn.onClick();
        if (assistantView != nullptr) for (auto& p : phrases) assistantView->sendForSnapshot (p);
    }
    void setControllers (MidiEngine*, Actions*, KeyboardControl*);
    void setControllerLibrary (ControllerLibrary*);
    /** Diagnostics ▸ updates: check on launch (persisted by MainComponent). */
    Switch updateToggle;
    std::function<void()> onUpdateCheckChanged;
    std::function<void()> onOpenFeedback;
    std::function<void()> onControllerOnlineChanged;
    /** Diagnostics ▸ performance profile: chosen by hand (0 COMPLETO, 1 NORMAL, 2 LIVIANO) or scan again. */
    std::function<void (int)> onPerformanceChosen;
    std::function<void()> onRescanComputer;
    std::function<juce::String()> computerSummary;     // last scan, one line
    void setScanning (bool);
    void refreshPerformance();
    void close();
    /** Snapshots: type this in the search field. */
    void searchForSnapshot (const juce::String& t)  { searchField.setText (t, true); }

    // Layout section talks to the main window through these.
    std::function<Workspace&()> currentWorkspace;
    std::function<void()> onWorkspaceEdited;
    std::function<void()> onStemsChanged;
    void refreshLayoutControls()                  { syncLayoutControls(); }
    std::function<void()> onResetSizes;
    std::function<void()> onClosed;
    std::function<void()> onAudioRoutingChanged;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    void timerCallback() override;
    void setSection (int);
    void syncLayoutControls();
    void buildPages();
    void applySearch();
    void layoutPages();
    bool searching() const                         { return searchField.getText().trim().isNotEmpty(); }
    void paintHeading (juce::Graphics&, juce::Rectangle<int>, const juce::String& title, const juce::String& sub, Icon);

    AudioEngine& engine;
    Library& library;
    int section = audio;

    juce::Rectangle<int> sheet, nav, content, headingArea;
    std::array<std::unique_ptr<NavItem>, numSections> navButtons;
    Button closeBtn { {}, Icon::close, Button::Style::ghost };
    juce::TextEditor searchField;
    juce::Viewport scroller;
    juce::Component holder;                                       // the page(s) inside the scroller
    std::array<std::unique_ptr<SettingsPage>, numSections> pages; // none for audio and controllers
    std::unique_ptr<SettingsPage> shortcuts;                      // search: "open Audio / Controladores"
    Button goAudio { "Abrir" }, goControllers { "Abrir" }, goKeys { "Abrir" };
    int matches = 0;
    struct SwatchRow : juce::Component
    {
        void resized() override
        {
            auto r = getLocalBounds();
            for (auto* c : getChildren()) { c->setBounds (r.removeFromLeft (getHeight())); r.removeFromLeft (10); }
        }
    } swatchRow;

    AudioSettingsView audioView { engine };

    // Appearance
    std::vector<std::unique_ptr<Button>> swatches;
    juce::TextEditor hexField;

    // Layout
    juce::Slider laneSlider;
    Button resetSizes { "Restablecer" };
    Segmented xfCurve { { "SUAVE", "CORTE", "POTENCIA" } };
    Segmented limCeiling { { "-0.1 dBTP", "-0.5 dBTP", "-1.0 dBTP" } };
    Segmented autoGainLevel { { "-6", "-9", "-11", "-14" } };     // LUFS; -9 as rekordbox
    static constexpr float autoGainLevels[4] { -6.0f, -9.0f, -11.0f, -14.0f };
    Button helpCommunity { "Unirme" }, helpInstagram { "Abrir Instagram" }, helpReport { "Escribir" }, helpDonate { juce::String::fromUTF8 ("♥  Donar") };
    Segmented perfSel { { "COMPLETO", "NORMAL", "LIVIANO" } };
    Button rescanBtn { "Revisar de nuevo" };
    bool scanning = false;
    Segmented stemMode { { juce::String::fromUTF8 ("RÁPIDO"), "CALIDAD" } };   // RÁPIDO by default (any computer)
    Segmented eqMode { { "FRECUENCIAS", "STEMS" } };
    Switch stemAutoToggle, autoCueToggle, mixHeadroomToggle, autoGainToggle;

    // Controllers
    class BindingList;
    void startLearnFlow();
    void layoutControllers (juce::Rectangle<int>);
    MidiEngine* midi = nullptr;
    ControllerLibrary* controllerLib = nullptr;
    Button wizardBtn { "Mapear con asistente" };
    Button importBtn { juce::String::fromUTF8 ("Importar mapeo de otro programa…") };
    std::unique_ptr<juce::FileChooser> importChooser;
    void importMapping (const juce::Array<juce::File>& files, const juce::String& controllerHint);
    std::unique_ptr<MappingWizardView> wizardView;
    Button aiBtn { juce::String::fromUTF8 ("✎  Mapear escribiendo") };
    std::unique_ptr<MapAssistantView> assistantView;
    Button driverBtn { juce::String(), Icon::none };
    juce::String driverPage;
    Switch onlineToggle;
    Actions* actions = nullptr;
    KeyboardControl* keyboard = nullptr;
    Segmented ctrlTab { { "MIDI", "TECLADO" } };
    Switch vinylToggle;
    juce::ToggleButton learnShift { "Capa SHIFT" };
    Button learnBtn { "Aprender control", Icon::plus }, cancelLearnBtn { "Cancelar" };
    std::unique_ptr<BindingList> bindingList;
    std::unique_ptr<KeyboardMapView> keyMap;
    juce::ListBox bindingBox;
    juce::Rectangle<int> monitorArea, ctrlStatusArea, ctrlListArea, mapCard, onlineArea;
    juce::String learnStatus;
};

} // namespace om
