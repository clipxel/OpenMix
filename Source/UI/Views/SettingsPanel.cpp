#include "SettingsPanel.h"
#include "../../Common/Performance.h"
#include "../Contact.h"
#include "../../Control/MappingImport.h"
#include "../../Engine/Recorder.h"

namespace om
{
/** Rows of the MIDI mapping table: control · action · deck · delete. */
class SettingsPanel::BindingList : public juce::ListBoxModel
{
public:
    BindingList (SettingsPanel& p) : panel (p) {}

    int getNumRows() override { return panel.midi != nullptr ? (int) panel.midi->bindings().size() : 0; }

    void paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool selected) override
    {
        if (panel.midi == nullptr || ! juce::isPositiveAndBelow (row, getNumRows())) return;
        const auto& b = panel.midi->bindings()[(size_t) row];
        auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h);
        if (selected) { g.setColour (colour (Col::bgControl)); g.fillRect (r); }
        else if (row % 2) { g.setColour (colour (Col::bgRaised).withAlpha (0.5f)); g.fillRect (r); }
        r.reduce (8, 0);

        const auto* info = panel.actions != nullptr ? panel.actions->find (b.action) : nullptr;
        Text::draw (g, b.describeControl(), r.removeFromLeft (150), font (Type::label), colour (Col::textSecondary));
        const bool script = b.action == "vdj";
        Text::draw (g, script ? juce::String ("VDJ: ") + b.script : info != nullptr ? info->label : b.action + " (desconocida)", r.removeFromLeft (210),
                    font (Type::body, Weight::medium), script || info != nullptr ? colour (Col::textPrimary) : colour (Col::error));
        Text::draw (g, b.deck >= 0 ? "Deck " + juce::String (b.deck + 1) : juce::String ("Global"), r.removeFromLeft (70),
                    font (Type::label), b.deck >= 0 ? Theme::get().deckColour (b.deck) : colour (Col::textTertiary));
        Text::draw (g, b.device == "*" ? juce::String ("Cualquier dispositivo") : b.device, r, font (Type::label), colour (Col::textTertiary));
    }

    void listBoxItemClicked (int row, const juce::MouseEvent& e) override
    {
        if (! e.mods.isPopupMenu() || panel.midi == nullptr) return;
        juce::PopupMenu m;
        m.addItem ("Eliminar este mapeo", [this, row]
        {
            auto& v = panel.midi->bindings();
            if (juce::isPositiveAndBelow (row, (int) v.size()))
            {
                v.erase (v.begin() + row);
                panel.midi->save();
                panel.bindingBox.updateContent();
                panel.bindingBox.repaint();
            }
        });
        m.showMenuAsync ({});
    }

    void deleteKeyPressed (int row) override
    {
        if (panel.midi == nullptr) return;
        auto& v = panel.midi->bindings();
        if (juce::isPositiveAndBelow (row, (int) v.size()))
        {
            v.erase (v.begin() + row);
            panel.midi->save();
            panel.bindingBox.updateContent();
        }
    }

    SettingsPanel& panel;
};
}

namespace om
{

static const char* sectionNames[] = { "General", "Audio", "Sonido", "Stems", "Pantalla", "Controladores", "Información", "Ayuda y contacto" };
static const Icon sectionIcons[] = { Icon::settings, Icon::speaker, Icon::waveform, Icon::music, Icon::layout, Icon::controller, Icon::cpu, Icon::support };
static const char* sectionSubtitles[] = {
    "Cómo aprovecha OpenMix tu computadora, qué hace al cargar un tema y las actualizaciones.",
    "Por dónde sale el sonido: altavoces, auriculares, tarjeta de audio o decks separados.",
    "Volumen de cada tema, protección del master y comportamiento del mixer.",
    "Separación de voz, batería, bajo y melodía con inteligencia artificial, en tu computadora.",
    "Colores y tamaños de la pantalla de OpenMix.",
    "Tu controlador DJ, sus mapeos y los atajos del teclado.",
    "Datos de OpenMix, del audio y de la biblioteca, útiles si algo no anda.",
    "Dudas, ideas o algo que no anda: te leemos y te respondemos." };

SettingsPanel::SettingsPanel (AudioEngine& e, Library& l) : engine (e), library (l)
{
    setWantsKeyboardFocus (true);

    for (int i = 0; i < numSections; ++i)
    {
        auto b = std::make_unique<NavItem> (juce::String::fromUTF8 (sectionNames[i]), sectionIcons[i]);
        b->onClick = [this, i] { searchField.clear(); applySearch(); setSection (i); };
        addAndMakeVisible (*b);
        navButtons[(size_t) i] = std::move (b);
    }

    addAndMakeVisible (closeBtn);
    closeBtn.setTooltip ("Cerrar (Esc)");
    closeBtn.onClick = [this] { close(); };

    searchField.setFont (font (Type::body).withHeight (13.0f));
    searchField.setTextToShowWhenEmpty ("Buscar un ajuste", colour (Col::textTertiary));
    searchField.setIndents (32, 9);
    searchField.setColour (juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
    searchField.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    searchField.setColour (juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
    searchField.onTextChange = [this] { applySearch(); };
    searchField.onFocusLost = [this] { repaint(); };
    searchField.onEscapeKey = [this] { if (searching()) { searchField.clear(); applySearch(); } else close(); };
    addAndMakeVisible (searchField);

    audioView.onRoutingChanged = [this] { if (onAudioRoutingChanged) onAudioRoutingChanged(); };
    addChildComponent (audioView);

    scroller.setViewedComponent (&holder, false);
    scroller.setScrollBarsShown (true, false);
    scroller.setScrollBarThickness (8);
    addChildComponent (scroller);

    // Appearance
    for (auto c : Theme::accentPresets())
    {
        auto b = std::make_unique<Button> (juce::String(), Icon::none, Button::Style::pad);
        b->setPadColour (c);
        b->onClick = [this, c] { Theme::get().setAccent (c); syncLayoutControls(); repaint(); };
        b->setTooltip ("#" + c.toDisplayString (false));
        swatchRow.addAndMakeVisible (*b);
        swatches.push_back (std::move (b));
    }
    hexField.setFont (font (Type::body).withHeight (13.0f));
    hexField.setJustification (juce::Justification::centred);
    hexField.setInputRestrictions (7, "#0123456789abcdefABCDEF");
    hexField.setTextToShowWhenEmpty ("#RRGGBB", colour (Col::textTertiary));
    hexField.onReturnKey = [this]
    {
        auto t = hexField.getText().trimCharactersAtStart ("#");
        if (t.length() == 6)
            Theme::get().setAccent (juce::Colour ((juce::uint32) (0xff000000u | (juce::uint32) t.getHexValue32())));
        repaint();
    };

    laneSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    laneSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    laneSlider.setRange (Workspace::minLane, Workspace::maxLane, 1);
    laneSlider.onValueChange = [this]
    {
        if (! currentWorkspace) return;
        currentWorkspace().laneHeight = (int) laneSlider.getValue();
        if (onWorkspaceEdited) onWorkspaceEdited();
    };
    resetSizes.onClick = [this] { if (onResetSizes) onResetSizes(); syncLayoutControls(); };

    // Sound
    limCeiling.setCompact (true);
    limCeiling.onChange = [this] (int i) { engine.limiter().ceilingDb = i == 0 ? -0.1f : i == 1 ? -0.5f : -1.0f; };
    autoGainToggle.onClick = [this] { engine.setAutoGain (autoGainToggle.getToggleState()); syncLayoutControls(); if (onStemsChanged) onStemsChanged(); repaint(); };
    autoGainLevel.setCompact (true);
    autoGainLevel.onChange = [this] (int i) { engine.setAutoGainTarget (autoGainLevels[(size_t) juce::jlimit (0, 3, i)]); if (onStemsChanged) onStemsChanged(); };
    mixHeadroomToggle.onClick = [this] { engine.mixHeadroom = mixHeadroomToggle.getToggleState(); if (onStemsChanged) onStemsChanged(); };
    xfCurve.setCompact (true);
    xfCurve.onChange = [this] (int c) { engine.crossfaderCurve = c; };
    eqMode.setCompact (true);
    eqMode.onChange = [this] (int i) { engine.setStemEq (i == 1); if (onStemsChanged) onStemsChanged(); };

    // Stems
    stemMode.setCompact (true);
    stemMode.onChange = [this] (int i)
    {
        engine.setStemMode (i == 1 ? StemMode::quality : StemMode::fast);
        if (onStemsChanged) onStemsChanged();
    };
    stemAutoToggle.onClick = [this] { engine.setStemAuto (stemAutoToggle.getToggleState()); if (onStemsChanged) onStemsChanged(); };

    // General
    perfSel.setCompact (true);
    perfSel.onChange = [this] (int i) { if (onPerformanceChosen) onPerformanceChosen (i); refreshPerformance(); };
    rescanBtn.onClick = [this] { if (onRescanComputer) onRescanComputer(); };
    autoCueToggle.onClick = [this] { for (int d = 0; d < AudioEngine::numDecks; ++d) engine.deck (d).setAutoCue (autoCueToggle.getToggleState()); };
    vinylToggle.onClick = [this] { for (int d = 0; d < AudioEngine::numDecks; ++d) engine.deck (d).setVinylMode (vinylToggle.getToggleState()); };
    updateToggle.onClick = [this] { if (onUpdateCheckChanged) onUpdateCheckChanged(); };

    // Help
    helpCommunity.onClick = [] { Contact::open (Contact::community()); };
    helpInstagram.onClick = [] { Contact::open (Contact::instagramChat()); };
    helpReport.onClick = [this] { close(); if (onOpenFeedback) onOpenFeedback(); };
    helpDonate.onClick = [] { Contact::open (Contact::donate()); };
    for (auto* b : { &helpCommunity, &helpInstagram, &helpReport, &helpDonate })
        b->setTextType (Type::body, Weight::semibold);
    helpDonate.setLitColour (juce::Colour (0xffe84f7a));
    helpDonate.setToggleState (true, juce::dontSendNotification);
    helpReport.useAccentWhenLit();
    helpReport.setToggleState (true, juce::dontSendNotification);

    goAudio.onClick = [this] { searchField.clear(); applySearch(); setSection (audio); };
    goControllers.onClick = [this] { searchField.clear(); applySearch(); ctrlTab.setSelected (0); setSection (controllers); };
    goKeys.onClick = [this] { searchField.clear(); applySearch(); ctrlTab.setSelected (1); setSection (controllers); };

    buildPages();
}

void SettingsPanel::buildPages()
{
    auto make = [this] (int s)
    {
        pages[(size_t) s] = std::make_unique<SettingsPage> (juce::String::fromUTF8 (sectionNames[s]), juce::String::fromUTF8 (sectionSubtitles[s]), sectionIcons[s]);
        holder.addChildComponent (*pages[(size_t) s]);
        return pages[(size_t) s].get();
    };
    const int sw = 46;   // switches

    {
        auto* p = make (general);
        p->group ("Esta computadora");
        p->row ("Perfil de rendimiento"_u, {}, &perfSel, 330).dynDesc = [] { return Performance::explain (Performance::current()); };
        auto& r = p->row ("Revisar la computadora"_u, {}, &rescanBtn, 150);
        r.dynDesc = [this] { return scanning ? "Revisando la computadora…"_u
                                             : computerSummary && computerSummary().isNotEmpty() ? computerSummary()
                                             : "OpenMix mide tu computadora y elige el perfil que mejor le queda."_u; };
        r.keys = "escanear procesador memoria ram velocidad liviano completo normal lenta";
        p->group ("Decks");
        p->row ("Auto cue"_u, "Al cargar un tema sin cue, lo pone en el primer golpe."_u, &autoCueToggle, sw).keys = "cue inicio golpe cargar";
        p->row ("Modo vinilo"_u, "El plato del controlador hace scratch al tocarlo arriba. Cada deck también tiene su botón VINYL."_u, &vinylToggle, sw).keys = "jog scratch plato";
        p->group ("Actualizaciones");
        p->row ("Buscar actualizaciones al abrir"_u, "Te avisa cuando hay una versión nueva y te pregunta antes de instalarla."_u, &updateToggle, sw).keys = "version nueva";
    }
    {
        auto* p = make (sound);
        p->group ("Volumen de cada tema");
        p->row ("Auto-gain"_u, "Al cargar un tema, OpenMix iguala su volumen con los demás. La perilla GAIN ajusta encima de eso."_u, &autoGainToggle, sw)
            .keys = "volumen nivel loudness lufs gain ganancia";
        p->row ("Nivel del auto-gain"_u, "En LUFS. -9 es como rekordbox; -14 deja más margen cuando suenan dos temas a la vez."_u, &autoGainLevel, 240)
            .keys = "lufs volumen";
        p->group ("Master");
        p->row ("Margen al mezclar"_u, "Con dos temas fuertes a fondo, el master se mantiene al nivel de uno solo y el limitador no aplasta el sonido."_u,
                &mixHeadroomToggle, sw).keys = "saturado aplastado bajo headroom limitador";
        p->row ("Techo del limitador"_u, "Hasta dónde puede llegar el master sin saturar. -0,5 dBTP es lo recomendado."_u, &limCeiling, 270)
            .keys = "limitador true peak saturacion clip";
        p->group ("Mixer");
        p->row ("Curva del crossfader"_u, "SUAVE para mezclas largas, CORTE para scratch, POTENCIA mantiene el volumen en el medio."_u, &xfCurve, 270)
            .keys = "crossfader scratch";
        p->row ("Ecualizador del canal"_u, "FRECUENCIAS: graves, medios y agudos de siempre. STEMS: graves = bombo y bajo, medios = voz o melodía, agudos = hi-hats."_u,
                &eqMode, 270).keys = "eq ecualizador graves medios agudos stems";
    }
    {
        auto* p = make (stems);
        p->group ({});
        p->row ("Modo de separación"_u, "RÁPIDO anda en cualquier computadora. CALIDAD suena más limpio, pero necesita una computadora potente."_u, &stemMode, 220)
            .keys = "rapido calidad voz bateria bajo melodia acapella";
        p->row ("Separar cada tema al cargarlo"_u, "Empieza apenas cargás el tema, por la parte que está sonando. Cada deck tiene además su botón STEMS para apagarlo."_u,
                &stemAutoToggle, sw).keys = "automatico cargar";
    }
    {
        auto* p = make (appearance);
        p->group ("Colores");
        auto& r = p->row ("Color de acento"_u, "El color de los botones encendidos y de los detalles de OpenMix."_u, &swatchRow,
                          (int) swatches.size() * 42, 32);
        r.below = true;
        r.keys = "color tema acento";
        p->row ("Color personalizado"_u, "Escribí un color en formato hex (#RRGGBB) y apretá Enter."_u, &hexField, 110).keys = "hex color";
        p->group ("Tamaños"_u);
        p->row ("Altura de las ondas"_u, "También podés arrastrar la línea que está debajo de las ondas."_u, &laneSlider, 240).keys = "waveform onda alto";
        p->row ("Tamaños originales"_u, "Vuelve las ondas, los paneles y la biblioteca a su tamaño de fábrica."_u, &resetSizes, 130).keys = "restablecer reset tamano";
    }
    {
        auto* p = make (info);
        auto val = [p] (const juce::String& t, std::function<juce::String()> v, std::function<juce::Colour()> c = nullptr) -> SettingsPage::Row&
        {
            auto& r = p->row (t, {});
            r.value = std::move (v);
            r.valueColour = std::move (c);
            return r;
        };
        p->group ("OpenMix");
        val ("Versión"_u, [] { return juce::String (JUCE_APPLICATION_VERSION_STRING); });
        val ("Perfil de rendimiento"_u, [] { return juce::String (Performance::name (Performance::current())); });
        val ("Tipografía"_u, [] { return Theme::get().fontFamily(); });
        p->group ("Motor de audio");
        val ("Estado"_u, [this] { return engine.getStatusDetail(); });
        val ("Frecuencia de muestreo"_u, [this] { return juce::String (engine.getSampleRate(), 0) + " Hz"; });
        val ("Buffer"_u, [this] { return juce::String (engine.getBufferSize()) + " muestras"; }).keys = "latencia";
        val ("Latencia de salida"_u, [this] { return juce::String (engine.getOutputLatencyMs(), 1) + " ms"; });
        val ("Carga del audio"_u, [this] { return juce::String ((int) std::round (engine.getCpuUsage() * 100)) + " %"; },
             [this] { return engine.getCpuUsage() > 0.7 ? colour (Col::warning) : colour (Col::textSecondary); }).keys = "dsp cpu";
        val ("Cortes de audio"_u, [this] { return juce::String (juce::jmax (0, engine.getXRunCount())); },
             [this] { return engine.getXRunCount() > 0 ? colour (Col::warning) : colour (Col::textSecondary); }).keys = "dropouts xruns";
        val ("Salida de auriculares"_u, [this] { return engine.hasHeadphoneOutput() ? "Disponible (salidas 3 y 4)"_u : "No disponible (hacen falta 4 salidas)"_u; });
        p->group ("Biblioteca");
        val ("Temas"_u, [this] { return juce::String ((int) library.tracks().size()); }).keys = "pistas canciones";
        val ("Análisis en cola"_u, [this] { return juce::String (library.pendingAnalysisCount()); }).keys = "bpm analizar";
        val ("Base de datos"_u, [] { return Library::dataFolder().getChildFile ("library.json").getFullPathName(); });
        val ("Grabaciones"_u, [] { return Recorder::defaultFolder().getFullPathName(); }).keys = "rec grabar";
    }
    {
        auto* p = make (help);
        p->group ("Hablemos");
        p->row ("Escribinos un comentario o reporte"_u, "¿Una duda, una idea o algo que no anda? Leemos todo y te respondemos personalmente."_u, &helpReport, 150)
            .keys = "error problema bug reporte";
        p->row ("Comunidad de WhatsApp"_u, "Otros DJs que usan OpenMix, novedades y ayuda entre todos."_u, &helpCommunity, 150);
        p->row ("Instagram"_u, juce::String (Contact::handle()) + " · también por mensaje directo."_u, &helpInstagram, 150);
        p->group ("Apoyá OpenMix"_u);
        p->row ("Hacé una donación"_u, Contact::donateNote(), &helpDonate, 150).keys = "donar aporte";
    }

    shortcuts = std::make_unique<SettingsPage> ("Otras secciones", juce::String(), Icon::chevronRight);
    holder.addChildComponent (*shortcuts);
    shortcuts->group ({});
    shortcuts->row ("Audio: salidas y auriculares"_u, "Altavoces, auriculares, tarjeta de audio, divisor en Y y decks separados."_u, &goAudio, 100)
        .keys = "tarjeta placa interfaz parlantes audifonos divisor latencia buffer entrada microfono salida";
    shortcuts->row ("Controladores y mapeos"_u, "Ver el controlador conectado, mapear, aprender controles o importar un mapeo de otro programa."_u, &goControllers, 100)
        .keys = "midi mapeo mapear aprender asistente importar virtualdj mixxx rekordbox driver internet shift denon pioneer";
    shortcuts->row ("Atajos del teclado"_u, "Qué hace cada tecla de la computadora en OpenMix."_u, &goKeys, 100).keys = "teclado teclas atajos";
}

SettingsPanel::~SettingsPanel()
{
    bindingBox.setModel (nullptr);
}

void SettingsPanel::setControllerLibrary (ControllerLibrary* lib)
{
    controllerLib = lib;
    addChildComponent (onlineToggle);
    addChildComponent (driverBtn);
    driverBtn.onClick = [this] { if (driverPage.isNotEmpty()) juce::URL (driverPage).launchInDefaultBrowser(); };
    onlineToggle.onClick = [this]
    {
        if (controllerLib != nullptr) controllerLib->setOnlineLookup (onlineToggle.getToggleState());
        if (onControllerOnlineChanged) onControllerOnlineChanged();
    };
}

void SettingsPanel::importMapping (const juce::Array<juce::File>& files, const juce::String& controllerHint)
{
    if (midi == nullptr) return;
    MappingImport::Result r;
    if (! files.isEmpty())
        r = MappingImport::fromFiles (files);
    else
        for (auto& s : MappingImport::findInstalled())
            if (s.controller == controllerHint) { r = MappingImport::convert (s); break; }
    if (r.controller.isEmpty()) r.controller = controllerHint;

    if (r.bindings.empty())
    {
        learnStatus = r.missingDefinition
            ? juce::String::fromUTF8 ("Ese archivo es solo el \"mapper\" de ") + r.controller
              + juce::String::fromUTF8 (": falta la definición del controlador (archivo de la carpeta Devices). Elegí los dos archivos juntos")
            : juce::String::fromUTF8 ("No se pudo leer ningún control de ese archivo (formatos: VirtualDJ .xml, Mixxx .midi.xml, rekordbox .csv)");
        repaint();
        return;
    }

    // Which connected controller gets it: the one with that model name, the only one connected,
    // or any (it will apply to whatever controller sends those messages).
    juce::String target = "*";
    const auto connected = midi->connectedInputs();
    for (auto& d : connected)
        if (ControllerLibrary::nameMatches (d, r.controller)) target = d;
    if (target == "*" && connected.size() == 1) target = connected[0];
    midi->installMapping (target, r.bindings);
    learnStatus = (r.basedOn.isNotEmpty()
                     ? juce::String::fromUTF8 ("Importado sobre el mapeo de OpenMix para ") + r.basedOn + ": "
                       + juce::String (r.changed) + juce::String::fromUTF8 (" controles con tus funciones")
                     : juce::String::fromUTF8 ("Importado: ") + juce::String ((int) r.bindings.size())
                       + juce::String::fromUTF8 (" asignaciones")) + (r.untranslated.isEmpty() ? juce::String()
                : juce::String::fromUTF8 (" · ") + juce::String (r.untranslated.size()) + juce::String::fromUTF8 (" funciones sin equivalente en OpenMix"));
    bindingBox.updateContent();
    repaint();
}

void SettingsPanel::setControllers (MidiEngine* m, Actions* a, KeyboardControl* k)
{
    midi = m;
    actions = a;
    keyboard = k;

    bindingList = std::make_unique<BindingList> (*this);
    bindingBox.setModel (bindingList.get());
    bindingBox.setRowHeight (24);
    bindingBox.setColour (juce::ListBox::backgroundColourId, colour (Col::bgField));
    addChildComponent (bindingBox);

    for (auto* c : std::initializer_list<juce::Component*> { &ctrlTab, &learnShift, &learnBtn, &cancelLearnBtn, &wizardBtn, &importBtn })
        addChildComponent (c);

    importBtn.onClick = [this]
    {
        // Mappings that DJ software on this computer already has, plus "choose a file".
        const auto found = MappingImport::findInstalled();
        juce::PopupMenu menu;
        menu.addSectionHeader (found.empty() ? juce::String::fromUTF8 ("No se encontraron mapeos de otros programas en esta computadora")
                                             : juce::String::fromUTF8 ("Encontrados en esta computadora"));
        for (size_t i = 0; i < found.size(); ++i)
            menu.addItem ((int) i + 1, found[i].controller);
        menu.addSeparator();
        menu.addItem (100000, juce::String::fromUTF8 ("Elegir archivo (VirtualDJ, Mixxx, rekordbox: .xml o .csv)…"));
        // Undo an import or edits: back to the mapping that ships with OpenMix.
        juce::StringArray restorable;
        if (midi != nullptr)
            for (auto& d : midi->connectedInputs())
                if (auto b = ControllerLibrary::findBundled (d)) restorable.add (d);
        if (! restorable.isEmpty()) menu.addSeparator();
        for (int i = 0; i < restorable.size(); ++i)
            menu.addItem (200000 + i, juce::String::fromUTF8 ("Volver al mapeo de OpenMix: ") + restorable[i]);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (importBtn), [this, found, restorable] (int r)
        {
            if (r >= 200000 && r - 200000 < restorable.size())
            {
                const auto device = restorable[r - 200000];
                const bool ok = controllerLib != nullptr && controllerLib->restoreLibraryMapping (device);
                learnStatus = ok ? juce::String::fromUTF8 ("Mapeo de OpenMix restaurado: ") + device
                                 : juce::String::fromUTF8 ("No se pudo restaurar el mapeo");
                bindingBox.updateContent();
                repaint();
                return;
            }
            if (r == 100000)
            {
                importChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8 ("Mapeo de otro programa"), juce::File(), "*.csv;*.xml");
                importChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                                              | juce::FileBrowserComponent::canSelectMultipleItems,
                                            [this] (const juce::FileChooser& fc) { if (! fc.getResults().isEmpty()) importMapping (fc.getResults(), {}); });
            }
            else if (juce::isPositiveAndBelow (r - 1, (int) found.size()))
            {
                const auto& s = found[(size_t) (r - 1)];
                auto res = MappingImport::convert (s);
                importMapping (juce::Array<juce::File>(), s.controller);
                juce::ignoreUnused (res);
            }
        });
    };

    if (midi != nullptr && actions != nullptr)
    {
        wizardView = std::make_unique<MappingWizardView> (*midi, *actions);
        addChildComponent (*wizardView);
        wizardView->onClosed = [this] { wizardView->setVisible (false); resized(); repaint(); };
        wizardBtn.useAccentWhenLit();
        wizardBtn.setToggleState (true, juce::dontSendNotification);
        wizardBtn.onClick = [this]
        {
            if (midi) midi->cancelLearn();
            wizardView->start();
            wizardView->setVisible (true);
            wizardView->toFront (false);
            resized();
        };
    }

    if (midi != nullptr && actions != nullptr)
    {
        assistantView = std::make_unique<MapAssistantView> (*midi, *actions, keyboard);
        addChildComponent (*assistantView);
        assistantView->onClosed = [this] { assistantView->setVisible (false); resized(); repaint(); };
        assistantView->onMapped = [this] { bindingBox.updateContent(); repaint(); };
        aiBtn.setToggleState (false, juce::dontSendNotification);
        aiBtn.onClick = [this]
        {
            if (midi) midi->cancelLearn();
            if (wizardView) wizardView->setVisible (false);
            assistantView->setVisible (true);
            assistantView->toFront (false);
            resized();
            assistantView->start();
        };
        addChildComponent (aiBtn);
    }

    if (keyboard != nullptr && actions != nullptr)
    {
        keyMap = std::make_unique<KeyboardMapView> (*keyboard, *actions);
        addChildComponent (*keyMap);
    }
    ctrlTab.setCompact (true);
    ctrlTab.onChange = [this] (int) { setSection (controllers); };
    vinylToggle.onClick = [this]
    {
        for (int d = 0; d < AudioEngine::numDecks; ++d) engine.deck (d).setVinylMode (vinylToggle.getToggleState());
    };
    learnBtn.useAccentWhenLit();
    learnBtn.onClick = [this] { startLearnFlow(); };
    cancelLearnBtn.onClick = [this]
    {
        if (midi) midi->cancelLearn();
        learnStatus = {};
        learnBtn.setToggleState (false, juce::dontSendNotification);
        repaint();
    };
}

void SettingsPanel::startLearnFlow()
{
    if (midi == nullptr || actions == nullptr) return;

    // Pick an action (grouped by category), then a deck if it is per-deck.
    juce::PopupMenu menu;
    std::map<juce::String, juce::PopupMenu> cats;
    juce::StringArray order;
    for (auto& info : actions->list())
    {
        if (! order.contains (info.category)) order.add (info.category);
        auto& sub = cats[info.category];
        if (info.perDeck)
        {
            juce::PopupMenu decks;
            for (int d = 0; d < AudioEngine::numDecks; ++d)
                decks.addItem ("Deck " + juce::String (d + 1), [this, id = info.id, d, label = info.label]
                {
                    learnStatus = juce::String::fromUTF8 ("Mové o apretá el control para «") + label + " · Deck "_u + juce::String (d + 1) + juce::String::fromUTF8 ("»…");
                    learnBtn.setToggleState (true, juce::dontSendNotification);
                    midi->startLearn (id, d, learnShift.getToggleState(), [this] (const MidiBinding& b)
                    {
                        learnStatus = juce::String::fromUTF8 ("Asignado: ") + b.describeControl();
                        learnBtn.setToggleState (false, juce::dontSendNotification);
                        bindingBox.updateContent();
                        repaint();
                    });
                    repaint();
                });
            sub.addSubMenu (info.label, decks);
        }
        else
        {
            sub.addItem (info.label, [this, id = info.id, label = info.label]
            {
                learnStatus = juce::String::fromUTF8 ("Mové o apretá el control para «") + label + juce::String::fromUTF8 ("»…");
                learnBtn.setToggleState (true, juce::dontSendNotification);
                midi->startLearn (id, -1, learnShift.getToggleState(), [this] (const MidiBinding& b)
                {
                    learnStatus = juce::String::fromUTF8 ("Asignado: ") + b.describeControl();
                    learnBtn.setToggleState (false, juce::dontSendNotification);
                    bindingBox.updateContent();
                    repaint();
                });
                repaint();
            });
        }
    }
    for (auto& c : order)
        menu.addSubMenu (c, cats[c]);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&learnBtn));
}

void SettingsPanel::layoutControllers (juce::Rectangle<int> c)
{
    const bool shown = section == controllers && ! searching();
    const bool midiTab = shown && ctrlTab.getSelected() == 0;
    ctrlTab.setVisible (shown);
    ctrlTab.setBounds (c.removeFromTop (28).withWidth (240));
    c.removeFromTop (14);

    {
        // A plugged-in controller whose driver is missing: one button to its official download page.
        driverPage = {};
        juce::String who;
        if (controllerLib != nullptr)
            for (auto& d : controllerLib->devices())
                if (d.driverPage.isNotEmpty()) { driverPage = d.driverPage; who = d.profileName.isNotEmpty() ? d.profileName : d.name; break; }
        driverBtn.setButtonText (juce::String::fromUTF8 ("Bajar el driver de ") + who);
        driverBtn.setVisible (midiTab && driverPage.isNotEmpty());
    }
    onlineToggle.setVisible (midiTab && controllerLib != nullptr);
    learnShift.setVisible (midiTab);
    learnBtn.setVisible (midiTab);
    wizardBtn.setVisible (midiTab && wizardView != nullptr);
    aiBtn.setVisible (midiTab && assistantView != nullptr);
    importBtn.setVisible (midiTab && midi != nullptr);
    cancelLearnBtn.setVisible (midiTab && midi != nullptr && midi->isLearning());
    bindingBox.setVisible (midiTab);
    if (assistantView != nullptr && assistantView->isVisible() && ! midiTab) assistantView->setVisible (false);
    if (wizardView != nullptr && wizardView->isVisible() && ! midiTab) { wizardView->setVisible (false); if (midi) midi->setCapture (nullptr); }
    if (keyMap != nullptr) keyMap->setVisible (shown && ! midiTab);

    if (! shown) return;
    if (! midiTab)
    {
        ctrlListArea = c;
        if (keyMap != nullptr) keyMap->setBounds (c);
        return;
    }

    // Card 1: what is connected (painted) and, if needed, its driver.
    monitorArea = c.removeFromTop (66);
    if (driverBtn.isVisible())
        driverBtn.setBounds (monitorArea.reduced (16, 0).removeFromRight (280).withSizeKeepingCentre (280, 30));
    c.removeFromTop (12);

    // Card 2: the ways to map.
    mapCard = c.removeFromTop (14 + 22 + 34 + 10 + 30 + 4 + 18 + 10);
    {
        auto m = mapCard.reduced (16, 14);
        m.removeFromTop (22);                                         // its title
        auto row = m.removeFromTop (34);
        if (wizardView != nullptr) { wizardBtn.setBounds (row.removeFromLeft (200)); row.removeFromLeft (Space::md); }
        if (assistantView != nullptr) { aiBtn.setBounds (row.removeFromLeft (200)); row.removeFromLeft (Space::md); }
        importBtn.setBounds (row.removeFromLeft (juce::jmin (260, row.getWidth())));
        m.removeFromTop (10);
        auto row2 = m.removeFromTop (30);
        learnBtn.setBounds (row2.removeFromLeft (170));
        row2.removeFromLeft (Space::lg);
        learnShift.setBounds (row2.removeFromLeft (120));
        row2.removeFromLeft (Space::md);
        cancelLearnBtn.setBounds (row2.removeFromLeft (100));
        m.removeFromTop (4);
        ctrlStatusArea = m.removeFromTop (18);
    }
    c.removeFromTop (12);

    // Online lookup: a switch with its sentence.
    onlineArea = c.removeFromTop (controllerLib != nullptr ? 30 : 0);
    if (controllerLib != nullptr)
        onlineToggle.setBounds (onlineArea.withWidth (46));
    c.removeFromTop (14 + 18);                                        // "N mapeos" painted above the list
    ctrlListArea = c;
    bindingBox.setBounds (c);
    if (wizardView != nullptr && wizardView->isVisible())
        wizardView->setBounds (c.removeFromTop (juce::jmin (c.getHeight(), 230)));
    if (assistantView != nullptr && assistantView->isVisible())
        assistantView->setBounds (c.removeFromTop (juce::jmin (c.getHeight(), 380)));
}

void SettingsPanel::show (int s)
{
    setVisible (true);
    toFront (true);
    searchField.clear();
    grabKeyboardFocus();
    setSection (s);
    startTimerHz (4);
}

void SettingsPanel::close()
{
    stopTimer();
    setVisible (false);
    if (onClosed) onClosed();
}

void SettingsPanel::setSection (int s)
{
    section = juce::jlimit (0, numSections - 1, s);
    if (controllerLib != nullptr) onlineToggle.setToggleState (controllerLib->onlineLookup(), juce::dontSendNotification);
    vinylToggle.setToggleState (engine.deck (0).isVinylMode() && engine.deck (1).isVinylMode(), juce::dontSendNotification);
    bindingBox.updateContent();
    perfSel.setSelected ((int) Performance::current());
    if (section == audio) audioView.refresh();
    syncLayoutControls();
    scroller.setViewPosition (0, 0);
    resized();
    repaint();
}

void SettingsPanel::applySearch()
{
    scroller.setViewPosition (0, 0);
    resized();
    repaint();
}

void SettingsPanel::setScanning (bool s)
{
    scanning = s;
    rescanBtn.setEnabled (! s);
    refreshPerformance();
}

void SettingsPanel::refreshPerformance()
{
    perfSel.setSelected ((int) Performance::current());
    if (isVisible()) layoutPages();
    repaint();
}

void SettingsPanel::syncLayoutControls()
{
    if (! currentWorkspace) return;
    const auto& w = currentWorkspace();
    laneSlider.setValue (w.laneHeight, juce::dontSendNotification);
    xfCurve.setSelected (engine.crossfaderCurve.load());
    {
        const float ceil = engine.limiter().ceilingDb.load();
        limCeiling.setSelected (ceil > -0.3f ? 0 : ceil > -0.75f ? 1 : 2);
    }
    autoGainToggle.setToggleState (engine.autoGain.load(), juce::dontSendNotification);
    {
        const float t = engine.autoGainTargetLufs.load();
        int best = 1;
        for (int i = 0; i < 4; ++i) if (std::abs (autoGainLevels[i] - t) < std::abs (autoGainLevels[best] - t)) best = i;
        autoGainLevel.setSelected (best);
        autoGainLevel.setEnabled (engine.autoGain.load());
    }
    mixHeadroomToggle.setToggleState (engine.mixHeadroom.load(), juce::dontSendNotification);
    autoCueToggle.setToggleState (engine.deck (0).isAutoCue(), juce::dontSendNotification);
    stemMode.setSelected (engine.stemMode.load() == (int) StemMode::quality ? 1 : 0);
    stemAutoToggle.setToggleState (engine.stemAuto.load(), juce::dontSendNotification);
    eqMode.setSelected (engine.stemEq.load() ? 1 : 0);
    if (! hexField.hasKeyboardFocus (false))
        hexField.setText ("#" + accent().toDisplayString (false), false);
}

void SettingsPanel::timerCallback()
{
    if (searching()) return;
    if (section == info)
        holder.repaint();
    if (section == controllers)
    {
        repaint (content);
        cancelLearnBtn.setVisible (ctrlTab.getSelected() == 0 && midi != nullptr && midi->isLearning());
        // Controllers come and go (and may need a driver): re-layout when that changes.
        juce::String page;
        if (controllerLib != nullptr)
            for (auto& d : controllerLib->devices())
                if (d.driverPage.isNotEmpty()) { page = d.driverPage; break; }
        if (page != driverPage)
            resized();
    }
}

bool SettingsPanel::keyPressed (const juce::KeyPress& k)
{
    if (k == juce::KeyPress::escapeKey) { close(); return true; }
    // Typing anywhere in the sheet starts a search.
    if (k.getTextCharacter() >= ' ' && ! k.getModifiers().isCommandDown() && ! hexField.hasKeyboardFocus (false))
    {
        searchField.grabKeyboardFocus();
        searchField.insertTextAtCaret (juce::String::charToString (k.getTextCharacter()));
        return true;
    }
    if (k == juce::KeyPress ('f', juce::ModifierKeys::commandModifier, 0)) { searchField.grabKeyboardFocus(); return true; }
    return false;
}

void SettingsPanel::mouseDown (const juce::MouseEvent& e)
{
    if (! sheet.contains (e.getPosition()))
        close();
}

void SettingsPanel::layoutPages()
{
    const bool search = searching();
    const bool on = search || pages[(size_t) section] != nullptr;
    scroller.setVisible (on);
    for (auto& p : pages) if (p != nullptr) p->setVisible (false);
    shortcuts->setVisible (false);
    matches = 0;
    if (! on) return;

    scroller.setBounds (content);
    const int w = juce::jmax (100, scroller.getWidth() - 14);
    const int pw = juce::jmin (w, 880);
    const int x = (w - pw) / 2;
    int y = 0;
    auto place = [&] (SettingsPage& p, bool show)
    {
        const int n = p.setFilter (search ? searchField.getText() : juce::String());
        p.setCompactHeading (search);
        if (! (search ? n > 0 : show)) return;
        matches += n;
        const int h = p.layout (pw);
        p.setBounds (x, y, pw, h);
        p.setVisible (true);
        y += h + (search ? 8 : 0);
    };
    for (int i = 0; i < numSections; ++i)
        if (pages[(size_t) i] != nullptr) place (*pages[(size_t) i], i == section);
    if (search) place (*shortcuts, false);
    holder.setSize (w, juce::jmax (y, scroller.getHeight()));
    holder.repaint();
}

void SettingsPanel::resized()
{
    auto r = getLocalBounds();
    sheet = r.withSizeKeepingCentre (juce::jmin (1180, r.getWidth() - 40), juce::jmin (780, r.getHeight() - 40));

    auto s = sheet;
    auto header = s.removeFromTop (54);
    closeBtn.setBounds (header.removeFromRight (54).reduced (14));
    nav = s.removeFromLeft (232);
    auto n = nav.reduced (14, 16);
    searchField.setBounds (n.removeFromTop (34));
    n.removeFromTop (16);
    const bool search = searching();
    for (int i = 0; i < numSections; ++i)
    {
        auto& b = navButtons[(size_t) i];
        b->setBounds (n.removeFromTop (38));
        b->setToggleState (! search && i == section, juce::dontSendNotification);
        n.removeFromTop (2);
    }

    content = s.withTrimmedLeft (1).reduced (30, 22);
    layoutPages();

    // Audio and Controladores: a heading like the pages, then their own view.
    auto c = content;
    headingArea = c.removeFromTop (84);
    audioView.setVisible (! search && section == audio);
    if (audioView.isVisible()) audioView.setBounds (c);
    layoutControllers (c);
}

void SettingsPanel::paintHeading (juce::Graphics& g, juce::Rectangle<int> r, const juce::String& t, const juce::String& sub, Icon i)
{
    auto line = r.removeFromTop (34).toFloat();
    Icons::draw (g, i, line.removeFromLeft (22.0f).withSizeKeepingCentre (22, 22), accent(), 1.8f);
    line.removeFromLeft (10.0f);
    Text::draw (g, t, line, font (Type::display, Weight::bold), colour (Col::textPrimary));
    r.removeFromTop (6);
    Text::draw (g, sub, r.removeFromTop (20).toFloat(), font (Type::body).withHeight (13.0f), colour (Col::textSecondary));
}

static void card (juce::Graphics& g, juce::Rectangle<int> r)
{
    g.setColour (colour (Col::bgRaised));
    g.fillRoundedRectangle (r.toFloat(), 10.0f);
    g.setColour (colour (Col::line));
    g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 10.0f, 1.0f);
}

void SettingsPanel::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colours::black.withAlpha (0.6f));

    auto s = sheet.toFloat();
    g.setColour (juce::Colours::black.withAlpha (0.45f));
    g.fillRoundedRectangle (s.translated (0, 6).expanded (3), 14.0f);
    g.setColour (colour (Col::bgPanel));
    g.fillRoundedRectangle (s, 12.0f);

    // Left column (search + sections), full height, rounded on the left.
    {
        juce::Graphics::ScopedSaveState ss (g);
        juce::Path clip;
        clip.addRoundedRectangle (s, 12.0f);
        g.reduceClipRegion (clip);
        g.setColour (colour (Col::bgRaised).withAlpha (0.75f));
        g.fillRect (s.withWidth ((float) nav.getRight() - s.getX()));
        g.setColour (colour (Col::line));
        g.fillRect ((float) nav.getRight(), s.getY(), 1.0f, s.getHeight());
    }
    g.setColour (colour (Col::lineStrong));
    g.drawRoundedRectangle (s.reduced (0.5f), 12.0f, 1.0f);

    // Header of the left column: the name of the sheet.
    {
        auto h = juce::Rectangle<float> (s.getX(), s.getY(), (float) nav.getRight() - s.getX(), 54.0f).reduced (20.0f, 0.0f);
        Text::draw (g, juce::String::fromUTF8 ("Configuración"), h, font (Type::timer, Weight::bold), colour (Col::textPrimary));
    }
    {
        auto f = searchField.getBounds().toFloat();
        g.setColour (colour (Col::bgField));
        g.fillRoundedRectangle (f, 8.0f);
        g.setColour (searchField.hasKeyboardFocus (true) ? accent().withAlpha (0.7f) : colour (Col::line));
        g.drawRoundedRectangle (f.reduced (0.5f), 8.0f, 1.0f);
        Icons::draw (g, Icon::search, f.removeFromLeft (32.0f).withSizeKeepingCentre (14, 14), colour (Col::textTertiary));
    }

    if (searching())
    {
        if (matches == 0)
        {
            auto m = content.withHeight (120).toFloat();
            Text::draw (g, juce::String::fromUTF8 ("No encontramos «") + searchField.getText().trim() + juce::String::fromUTF8 ("»"),
                        m.removeFromTop (34.0f), font (Type::timer, Weight::semibold), colour (Col::textPrimary));
            Text::draw (g, juce::String::fromUTF8 ("Probá con otra palabra, por ejemplo: auriculares, volumen, stems, MIDI o color."),
                        m.removeFromTop (22.0f), font (Type::body).withHeight (13.0f), colour (Col::textSecondary));
        }
        return;
    }

    if (section == audio || section == controllers)
        paintHeading (g, headingArea, juce::String::fromUTF8 (sectionNames[section]), juce::String::fromUTF8 (sectionSubtitles[section]),
                      sectionIcons[section]);

    if (section != controllers || ctrlTab.getSelected() != 0) return;
    if (midi == nullptr)
    {
        Text::draw (g, "Control MIDI no disponible en este modo.", monitorArea.toFloat(), font (Type::body), colour (Col::textTertiary));
        return;
    }

    // Card 1: connected controllers and the last message.
    card (g, monitorArea);
    {
        auto mon = monitorArea.reduced (16, 12).toFloat();
        if (driverBtn.isVisible()) mon.removeFromRight (296.0f);
        const auto devices = midi->connectedInputs();
        auto dot = mon.removeFromLeft (30.0f).withSizeKeepingCentre (30, 30);
        g.setColour ((devices.isEmpty() ? colour (Col::textTertiary) : colour (Col::sync)).withAlpha (0.15f));
        g.fillEllipse (dot);
        Icons::draw (g, Icon::controller, dot.reduced (7.0f), devices.isEmpty() ? colour (Col::textTertiary) : colour (Col::sync));
        mon.removeFromLeft (12.0f);
        juce::StringArray shown;
        if (controllerLib != nullptr)
        {
            using S = ControllerLibrary::Status;
            for (auto& d : controllerLib->devices())
                shown.add (d.name + juce::String::fromUTF8 (" — ")
                           + (d.status == S::mapped       ? juce::String::fromUTF8 ("mapeo de OpenMix (") + d.profileName + ")"
                            : d.status == S::mappedByUser ? juce::String ("mapeo propio")
                            : d.status == S::searching    ? juce::String::fromUTF8 ("buscando mapeo…")
                            : d.status == S::noMapping    ? juce::String::fromUTF8 ("sin mapeo: usá el asistente o Aprender control")
                            : d.status == S::needsDriver  ? juce::String::fromUTF8 ("conectado, falta su driver")
                                                          : juce::String::fromUTF8 ("no se pudo descargar el mapeo"))
                           + (d.driverPage.isNotEmpty() && d.status != S::needsDriver ? juce::String::fromUTF8 (" · falta su driver") : juce::String()));
        }
        else shown = devices;
        Text::draw (g, shown.isEmpty() ? juce::String ("No hay controladores conectados") : shown.joinIntoString ("  ·  "_u),
                    mon.removeFromTop (22.0f), font (Type::body, Weight::semibold).withHeight (14.0f), colour (Col::textPrimary));
        const bool recent = juce::Time::getMillisecondCounter() - midi->lastMessageTime() < 1500;
        Text::draw (g, midi->lastMessageText().isNotEmpty() ? juce::String::fromUTF8 ("Último mensaje: ") + midi->lastMessageText()
                                                            : juce::String::fromUTF8 ("Conectá un controlador o tocá uno de sus botones…"),
                    mon.removeFromTop (20.0f), font (Type::body).withHeight (12.5f), recent ? colour (Col::play) : colour (Col::textTertiary));
    }

    // Card 2: mapping tools.
    card (g, mapCard);
    Text::draw (g, "MAPEAR TU CONTROLADOR", mapCard.reduced (16, 14).removeFromTop (16).toFloat(), font (Type::label, Weight::semibold),
                colour (Col::textTertiary));
    if (learnStatus.isNotEmpty())
        Text::draw (g, learnStatus, ctrlStatusArea.toFloat(), font (Type::body, Weight::medium), midi->isLearning() ? colour (Col::warning) : colour (Col::play));
    else
        Text::draw (g, juce::String::fromUTF8 ("El asistente te pide tocar cada control. Escribiendo: «el pad 1 dispara el sampler». Aprender: elegís una función y tocás el control."),
                    ctrlStatusArea.toFloat(), font (Type::body).withHeight (12.0f), colour (Col::textTertiary));

    if (controllerLib != nullptr)
        Text::draw (g, juce::String::fromUTF8 ("Al conectar un controlador, buscar su mapeo en internet (solo se baja la lista pública de mapeos)"),
                    onlineArea.withTrimmedLeft (58).toFloat(), font (Type::body).withHeight (13.0f), colour (Col::textPrimary));

    Text::draw (g, juce::String ((int) midi->bindings().size()) + juce::String::fromUTF8 (" MAPEOS  ·  clic derecho o ⌫ para borrar"),
                ctrlListArea.toFloat().withY ((float) ctrlListArea.getY() - 22.0f).withHeight (16.0f), font (Type::label, Weight::semibold),
                colour (Col::textTertiary));
}

} // namespace om
