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
#include <juce_audio_utils/juce_audio_utils.h>

namespace om
{

/** In-window settings sheet (no extra OS windows). Sections share the panel language. */
class SettingsPanel : public juce::Component, private juce::Timer
{
public:
    enum Section { audio = 0, appearance, layout, controllers, diagnostics, help, numSections };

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
    juce::ToggleButton updateToggle { juce::String::fromUTF8 ("Buscar actualizaciones al abrir OpenMix (te pregunta antes de actualizar)") };
    std::function<void()> onUpdateCheckChanged;
    std::function<void()> onOpenFeedback;
    std::function<void()> onControllerOnlineChanged;
    void close();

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

    AudioEngine& engine;
    Library& library;
    int section = audio;

    juce::Rectangle<int> sheet, nav, content;
    std::array<std::unique_ptr<Button>, numSections> navButtons;
    Button closeBtn { {}, Icon::close, Button::Style::ghost };

    AudioSettingsView audioView { engine };

    // Appearance
    std::vector<std::unique_ptr<Button>> swatches;
    juce::TextEditor hexField;

    // Layout
    juce::Slider laneSlider;
    Button resetSizes { juce::String::fromUTF8 ("Restablecer tamaños originales") };
    Segmented xfCurve { { "SUAVE", "CORTE", "POTENCIA" } };
    Segmented limCeiling { { "-0.1 dBTP", "-0.5 dBTP", "-1.0 dBTP" } };
    Segmented autoGainLevel { { "-6", "-9", "-11", "-14" } };     // LUFS; -9 as rekordbox
    static constexpr float autoGainLevels[4] { -6.0f, -9.0f, -11.0f, -14.0f };
    Button helpCommunity { "Unirme a la comunidad (WhatsApp)" }, helpInstagram { "Escribir por Instagram" }, helpReport { "Escribinos un comentario o reporte" }, helpDonate { juce::String::fromUTF8 ("♥  Apoyá OpenMix con una donación") };
    Segmented stemMode { { juce::String::fromUTF8 ("RÁPIDO"), "CALIDAD" } };   // RÁPIDO by default (any computer)
    Segmented eqMode { { "FRECUENCIAS", "STEMS" } };
    juce::ToggleButton stemAutoToggle { juce::String::fromUTF8 ("Separar cada tema al cargarlo (si el modelo ya está bajado)") };
    juce::ToggleButton autoCueToggle { "Auto cue: al cargar un tema sin cue, ponerlo en el primer golpe" };
    juce::ToggleButton mixHeadroomToggle { juce::String::fromUTF8 ("Margen al mezclar: con dos temas a fondo, el master baja 3 dB en vez de aplastarse") };
    juce::ToggleButton autoGainToggle { juce::String::fromUTF8 ("Auto-gain al cargar · nivel (LUFS):") };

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
    Button aiBtn { juce::String::fromUTF8 ("✎  Mapear escribiendo (IA, sin internet)") };
    std::unique_ptr<MapAssistantView> assistantView;
    Button driverBtn { juce::String(), Icon::none };
    juce::String driverPage;
    juce::ToggleButton onlineToggle { juce::String::fromUTF8 ("Al conectar un controlador, buscar su mapeo en internet (solo se descarga la lista pública de mapeos)") };
    Actions* actions = nullptr;
    KeyboardControl* keyboard = nullptr;
    Segmented ctrlTab { { "MIDI", "TECLADO" } };
    juce::ToggleButton vinylToggle { juce::String::fromUTF8 ("Modo vinilo en ambos decks (cada deck tiene su botón VINYL)") }, learnShift { "Capa SHIFT" };
    Button learnBtn { "Aprender control", Icon::plus }, cancelLearnBtn { "Cancelar" };
    std::unique_ptr<BindingList> bindingList;
    std::unique_ptr<KeyboardMapView> keyMap;
    juce::ListBox bindingBox;
    juce::Rectangle<int> monitorArea, ctrlStatusArea, ctrlListArea;
    juce::String learnStatus;
};

} // namespace om
