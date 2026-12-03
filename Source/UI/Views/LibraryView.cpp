#include "LibraryView.h"
#include "../ControlLayout.h"
#include <set>
#include "../../Engine/AudioEngine.h"
#include "../../Library/MetadataReader.h"

namespace om
{

enum ColumnId { colStatus = 1, colTitle, colArtist, colBpm, colKey, colTime, colGenre, colComment, colAnalysis, colAdded, colPlays };

static juce::String durationText (double s)
{
    if (s <= 0.0) return "—"_u;
    const int t = (int) std::round (s);
    return juce::String (t / 60) + ":" + juce::String (t % 60).paddedLeft ('0', 2);
}

static juce::String analysisText (Track::Analysis a)
{
    switch (a)
    {
        case Track::Analysis::done:      return "Analizado";
        case Track::Analysis::analysing: return juce::String::fromUTF8 ("Analizando…");
        case Track::Analysis::failed:    return "Error";
        case Track::Analysis::pending:   return "Pendiente";
    }
    return {};
}

//==============================================================================
class LibraryView::SourceTree : public juce::Component
{
public:
    explicit SourceTree (LibraryView& v) : view (v)
    {
        tree.setRootItemVisible (false);
        tree.setDefaultOpenness (false);          // sections are opened explicitly; explorer folders stay closed
        tree.setIndentSize (12);
        tree.setColour (juce::TreeView::backgroundColourId, colour (Col::bgPanel));
        addAndMakeVisible (tree);
        rebuild();
    }

    ~SourceTree() override { tree.setRootItem (nullptr); }

    void resized() override { tree.setBounds (getLocalBounds()); }

    struct Item : public juce::TreeViewItem
    {
        Item (LibraryView& v, juce::String t, Icon i, std::optional<Source> s, int c = -1)
            : view (v), text (std::move (t)), icon (i), source (std::move (s)), count (c) {}

        bool mightContainSubItems() override
        {
            if (driveFolder.isNotEmpty()) return ! view.driveListing.count (driveFolder) || getNumSubItems() > 0;
            return dir.isNotEmpty() ? (! listed || getNumSubItems() > 0) : getNumSubItems() > 0;
        }

        // EXPLORADOR folders list their sub-folders when first opened.
        juce::String dir;
        bool listed = false;
        // Google Drive: a folder whose sub-folders are asked for when it opens; or an action ("Conectar…").
        juce::String driveFolder;
        std::function<void()> action;

        // A device's playlist folder (rekordbox USB): starts closed, a click opens / closes it, and it stays
        // as the user left it when the list is rebuilt.
        juce::String folderKey;
        std::set<juce::String>* openFolders = nullptr;
        void itemOpennessChanged (bool isNowOpen) override
        {
            if (isNowOpen && driveFolder.isNotEmpty() && ! view.driveListing.count (driveFolder))
                view.driveRequest (driveFolder);
            if (folderKey.isNotEmpty() && openFolders != nullptr)
            {
                if (isNowOpen) openFolders->insert (folderKey); else openFolders->erase (folderKey);
                return;
            }
            if (! isNowOpen || dir.isEmpty() || listed) return;
            listed = true;
            juce::Array<juce::File> subs;
            for (const auto& e : juce::RangedDirectoryIterator (juce::File (dir), false, "*", juce::File::findDirectories))
            {
                const auto f = e.getFile();
                if (f.isHidden() || f.getFileName().startsWith (".") || f.getFileExtension().equalsIgnoreCase (".app")
                    || f.getFileExtension().equalsIgnoreCase (".bundle") || f.getFileExtension().equalsIgnoreCase (".photoslibrary"))
                    continue;
                subs.add (f);
            }
            std::sort (subs.begin(), subs.end(), [] (const juce::File& a, const juce::File& b)
                       { return a.getFileName().compareNatural (b.getFileName()) < 0; });
            for (auto& f : subs)
                addSubItem (makeDir (view, f.getFileName(), f, Icon::folder));
            treeHasChanged();
        }
        static Item* makeDir (LibraryView& v, const juce::String& name, const juce::File& f, Icon ic)
        {
            Source s; s.kind = Source::Kind::explorer; s.path = f.getFullPathName();
            auto* it = new Item (v, name, ic, s);
            it->dir = f.getFullPathName();
            it->setOpenness (juce::TreeViewItem::Openness::opennessClosed);
            return it;
        }
        int  getItemHeight() const override           { return source.has_value() || folderStyle ? 24 : 26; }
        bool canBeSelected() const override           { return source.has_value(); }
        bool folderStyle = false;   // device folder: looks like an entry, holds playlists
        bool section = false;       // EXPLORADOR, DISPOSITIVOS, HISTORIAL…: a click (or the browse knob) folds it
        juce::String getUniqueName() const override   { return text; }
        juce::String getTooltip() override             { return dir.isNotEmpty() ? dir : text; }

        void paintItem (juce::Graphics& g, int w, int h) override
        {
            auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h);
            const bool knob = view.tree != nullptr && view.tree->focused == this && view.isBrowsingSidebar();   // where the browse knob stands
            if (! source.has_value() && ! folderStyle)
            {
                if (knob)
                {
                    g.setColour (accent().withAlpha (0.18f));
                    g.fillRoundedRectangle (r.reduced (0, 1), Radius::sm);
                }
                Text::caption (g, text, r.withTrimmedLeft (2.0f), knob ? accent() : colour (Col::textTertiary), juce::Justification::centredLeft);
                return;
            }

            const bool sel = source.has_value() && view.source == *source;
            if (knob && ! sel)
            {
                g.setColour (accent().withAlpha (0.18f));
                g.fillRoundedRectangle (r.reduced (0, 1), Radius::sm);
            }
            if (sel)
            {
                g.setColour (colour (Col::bgControl));
                g.fillRoundedRectangle (r.reduced (0, 1), Radius::sm);
                g.setColour (accent());
                g.fillRoundedRectangle (r.reduced (0, 5).withWidth (2.0f), 1.0f);
            }
            else if (isDropTarget)
            {
                g.setColour (accent().withAlpha (0.2f));
                g.fillRoundedRectangle (r.reduced (0, 1), Radius::sm);
            }

            auto content = r.reduced (8.0f, 0.0f);
            Icons::draw (g, icon, content.removeFromLeft (14.0f).withSizeKeepingCentre (13, 13),
                         sel ? accent() : colour (Col::textSecondary));
            content.removeFromLeft (8.0f);
            if (count >= 0)
                Text::drawTabular (g, juce::String (count), content.removeFromRight (40.0f), font (Type::label),
                                   colour (Col::textTertiary), juce::Justification::centredRight);
            Text::draw (g, text, content, font (Type::body, sel ? Weight::medium : Weight::regular),
                        colour (sel ? Col::textPrimary : Col::textSecondary));
        }

        void itemClicked (const juce::MouseEvent& e) override
        {
            if (action) { action(); return; }
            if (folderStyle || section) { setOpen (! isOpen()); return; }
            if (! source.has_value()) return;
            if (e.mods.isPopupMenu()) { showMenu(); return; }
            view.selectSource (*source);
        }

        void showMenu()
        {
            juce::PopupMenu m;
            auto& lib = view.library;
            if (source->kind == Source::Kind::drive && view.drive != nullptr)
            {
                const auto id = source->path;
                const bool linkedTop = std::any_of (view.drive->folders().begin(), view.drive->folders().end(),
                                                    [&] (const GoogleDrive::Folder& f) { return f.id == id; });
                m.addItem ("Actualizar", [this, id]
                {
                    view.driveListing.erase (id);
                    view.driveRequest (id);
                    if (const auto root = view.driveRootFor (id); root.isNotEmpty()) view.driveEnsureIndex (root, true);
                });
                m.addItem (juce::String::fromUTF8 ("Agregar a la colección (descargar la carpeta)"), [this, id] { view.driveSaveFolder (id); });
                m.addSeparator();
                if (linkedTop)
                    m.addItem ("Quitar esta carpeta de OpenMix", [this, id] { view.drive->unlinkFolder (id); view.tree->rebuild(); });
                m.showMenuAsync ({});
                return;
            }
            if (source->kind == Source::Kind::playlist)
            {
                const int idx = source->index;
                m.addItem ("Renombrar…"_u, [this, idx]
                {
                    auto* w = new juce::AlertWindow ("Renombrar playlist", {}, juce::MessageBoxIconType::NoIcon);
                    w->addTextEditor ("name", view.library.playlists()[(size_t) idx].name);
                    w->addButton ("Renombrar", 1, juce::KeyPress (juce::KeyPress::returnKey));
                    w->addButton ("Cancelar", 0, juce::KeyPress (juce::KeyPress::escapeKey));
                    auto& lv = view;
                    w->enterModalState (true, juce::ModalCallbackFunction::create ([w, idx, &lv] (int r)
                    {
                        if (r == 1 && w->getTextEditorContents ("name").trim().isNotEmpty())
                            lv.library.renamePlaylist (idx, w->getTextEditorContents ("name").trim());
                    }), true);
                });
                m.addItem ("Eliminar playlist", [&lib, idx] { lib.deletePlaylist (idx); });
            }
            else if (source->kind == Source::Kind::folder)
            {
                const auto folder = lib.folders()[source->index];
                m.addItem ("Volver a escanear", [&lib] { lib.rescan(); });
                m.addItem ("Mostrar en Finder", [folder] { folder.revealToUser(); });
                m.addSeparator();
                m.addItem ("Quitar carpeta de la biblioteca", [&lib, folder] { lib.removeFolder (folder); });
            }
            else if (source->kind == Source::Kind::explorer)
            {
                const juce::File folder (source->path);
                const bool inside = std::any_of (lib.folders().begin(), lib.folders().end(),
                                                 [&] (const juce::File& f) { return folder == f || folder.isAChildOf (f); });
                m.addItem (inside ? juce::String::fromUTF8 ("Ya está en la colección") : juce::String::fromUTF8 ("Agregar a la colección"), ! inside, false,
                           [this, &lib, folder]
                           {
                               lib.addFolder (folder);
                               view.driveStatus = juce::String::fromUTF8 ("Carpeta agregada a la colección: ") + folder.getFileName();
                               view.tree->rebuild();
                               view.repaint();
                           });
                m.addItem ("Mostrar en Finder", [folder] { folder.revealToUser(); });
            }
            else if (source->kind == Source::Kind::history)
            {
                m.addItem ("Borrar historial", [&lib] { lib.clearHistory(); });
            }
            else return;

            m.showMenuAsync ({});
        }

        bool isInterestedInDragSource (const juce::DragAndDropTarget::SourceDetails& d) override
        {
            return source.has_value() && source->kind == Source::Kind::playlist && d.description.toString().startsWith ("track:");
        }

        void itemDropped (const juce::DragAndDropTarget::SourceDetails& d, int) override
        {
            juce::StringArray paths;
            paths.addLines (d.description.toString().fromFirstOccurrenceOf ("track:", false, false));
            view.library.addToPlaylist (source->index, paths);
        }


        LibraryView& view;
        juce::String text;
        Icon icon;
        std::optional<Source> source;
        int count;
        bool isDropTarget = false;
    };

    /** What the tree shows (counts and names): rebuilt only when it changes, not on every analysed track. */
    juce::String signature() const
    {
        auto& lib = view.library;
        juce::String sig;
        sig << (int) lib.tracks().size() << "|" << lib.folders().size() << "|" << (int) lib.history().size() << "|";
        for (auto& p : lib.playlists()) sig << p.name << ":" << p.paths.size() << ",";
        for (auto& d : view.devices.devices()) sig << "|" << d->ex->volumeName << ":" << (int) d->tracks.size();
        for (auto& v : view.devices.volumes()) sig << "|" << v.getFullPathName();
        if (view.drive != nullptr)
        {
            sig << "|drive:" << (view.drive->isSignedIn() ? 1 : 0) << (view.drive->canRead() ? 1 : 0);
            for (auto& f : view.drive->folders()) sig << "," << f.id;
            sig << "|" << (int) view.driveListing.size();
        }
        return sig;
    }

    void rebuildIfChanged()
    {
        const auto sig = signature();
        if (sig == lastSignature) { repaintAll(); return; }
        rebuild();
    }

    void rebuild()
    {
        lastSignature = signature();
        auto& lib = view.library;
        auto root = std::make_unique<Item> (view, "root", Icon::none, std::nullopt);

        root->addSubItem (new Item (view, "Colección"_u, Icon::collection, Source { Source::Kind::collection, 0, {} }, (int) lib.tracks().size()));

        // Sections, devices and folders start folded; a click or the browse knob unfolds them, and they stay
        // as the user left them when the list is rebuilt.
        auto foldable = [this] (Item* it, const juce::String& key)
        {
            it->folderKey = key;
            it->section = ! it->source.has_value() && ! it->folderStyle;
            it->setOpenness (openFolders.count (key) ? juce::TreeViewItem::Openness::opennessOpen : juce::TreeViewItem::Openness::opennessClosed);
            it->openFolders = &openFolders;
        };
        auto* explorer = new Item (view, "Explorador", Icon::none, std::nullopt);
        {
            Source all; all.kind = Source::Kind::computer;
            explorer->addSubItem (new Item (view, "Buscar en el equipo", Icon::search, all));
            using SL = juce::File::SpecialLocationType;
            const auto home = juce::File::getSpecialLocation (SL::userHomeDirectory);
            const std::pair<const char*, juce::File> places[] = {
                { "Música",     juce::File::getSpecialLocation (SL::userMusicDirectory) },
                { "Descargas",  home.getChildFile ("Downloads") },
                { "Escritorio", juce::File::getSpecialLocation (SL::userDesktopDirectory) },
                { "Documentos", juce::File::getSpecialLocation (SL::userDocumentsDirectory) },
                { "Inicio",     home } };
            for (auto& [name, f] : places)
                if (f.isDirectory())
                    explorer->addSubItem (Item::makeDir (view, juce::String::fromUTF8 (name), f, Icon::folder));
            for (auto& v : view.devices.volumes())
                explorer->addSubItem (Item::makeDir (view, v.getFileName(), v, Icon::eject));
        }
        foldable (explorer, "section|Explorador");
        root->addSubItem (explorer);

        auto* folders = new Item (view, "Carpetas", Icon::none, std::nullopt);
        for (int i = 0; i < lib.folders().size(); ++i)
            folders->addSubItem (new Item (view, lib.folders()[i].getFileName(), Icon::folder, Source { Source::Kind::folder, i, {} }));
        foldable (folders, "section|Carpetas");
        root->addSubItem (folders);

        auto* lists = new Item (view, "Playlists", Icon::none, std::nullopt);
        for (int i = 0; i < (int) lib.playlists().size(); ++i)
            lists->addSubItem (new Item (view, lib.playlists()[(size_t) i].name, Icon::playlist, Source { Source::Kind::playlist, i, {} },
                                         lib.playlists()[(size_t) i].paths.size()));
        foldable (lists, "section|Playlists");
        root->addSubItem (lists);

        auto* hist = new Item (view, "Historial", Icon::none, std::nullopt);
        hist->addSubItem (new Item (view, "Todo el historial", Icon::history, Source { Source::Kind::history, 0, {} }, (int) lib.history().size()));
        juce::StringArray days;
        for (auto it = lib.history().rbegin(); it != lib.history().rend(); ++it)
            days.addIfNotAlreadyThere (it->time.formatted ("%Y-%m-%d"));
        for (int i = 0; i < juce::jmin (10, days.size()); ++i)
            hist->addSubItem (new Item (view, days[i], Icon::history, Source { Source::Kind::historyDay, 0, days[i] }));
        foldable (hist, "section|Historial");
        root->addSubItem (hist);

        // GOOGLE DRIVE: sign in, then folders linked by their address (own or shared), opened on demand.
        if (view.drive != nullptr)
        {
            auto* gd = new Item (view, "Google Drive", Icon::none, std::nullopt);
            auto actionItem = [this] (const juce::String& text, std::function<void()> fn)
            {
                auto* a = new Item (view, text, Icon::plus, std::nullopt);
                a->folderStyle = true;
                a->action = std::move (fn);
                return a;
            };
            std::function<Item* (const juce::String&, const juce::String&, int)> driveFolderItem = [&] (const juce::String& id, const juce::String& name, int depth)
            {
                Source s; s.kind = Source::Kind::drive; s.path = id;
                auto* it = new Item (view, name, Icon::folder, s);
                it->driveFolder = id;
                view.driveNames[id] = name;
                if (auto found = view.driveListing.find (id); found != view.driveListing.end() && depth < 12)
                    for (auto& e : found->second)
                        if (e.folder) it->addSubItem (driveFolderItem (e.id, e.name, depth + 1));
                it->folderKey = "drive|" + id;
                it->setOpenness (openFolders.count (it->folderKey) ? juce::TreeViewItem::Openness::opennessOpen : juce::TreeViewItem::Openness::opennessClosed);
                it->openFolders = &openFolders;
                return it;
            };
            if (! view.drive->isSignedIn())
                gd->addSubItem (actionItem (GoogleDrive::hasApiKey() ? juce::String::fromUTF8 ("Iniciar sesión con Google (tu propio Drive)…")
                                                                     : juce::String::fromUTF8 ("Iniciar sesión con Google…"),
                                            [v = &view] { v->driveConnect(); }));
            if (view.drive->canRead())      // without signing in: folders shared "anyone with the link"
            {
                if (! view.drive->folders().empty())
                {
                    Source all; all.kind = Source::Kind::drive; all.path = "*";      // every linked folder at once
                    gd->addSubItem (new Item (view, "Buscar en todo Drive", Icon::search, all));
                }
                for (auto& f : view.drive->folders()) gd->addSubItem (driveFolderItem (f.id, f.name, 0));
                gd->addSubItem (actionItem (juce::String::fromUTF8 ("Agregar carpeta (enlace)…"), [v = &view] { v->driveAddFolder(); }));
            }
            foldable (gd, "section|Google Drive");
            root->addSubItem (gd);
        }

        if (! view.devices.devices().empty())
        {
            auto* devs = new Item (view, "Dispositivos", Icon::none, std::nullopt);
            for (int di = 0; di < (int) view.devices.devices().size(); ++di)
            {
                const auto& dev = *view.devices.devices()[(size_t) di];
                auto* d = new Item (view, dev.ex->volumeName, Icon::collection, Source { Source::Kind::device, di, {}, -1 }, (int) dev.tracks.size());

                // Rebuild the device's folder tree (parent id 0 = root).
                std::function<void (Item*, int)> addChildren = [&] (Item* parent, int parentId)
                {
                    for (auto& p : dev.ex->playlists)
                    {
                        if (p.parentId != parentId) continue;
                        if (p.isFolder)
                        {
                            auto* f = new Item (view, p.name, Icon::folder, std::nullopt);
                            f->folderStyle = true;
                            addChildren (f, p.id);
                            f->folderKey = dev.ex->volumeName + "|" + juce::String (p.id);
                            f->setOpenness (openFolders.count (f->folderKey) ? juce::TreeViewItem::Openness::opennessOpen
                                                                             : juce::TreeViewItem::Openness::opennessClosed);
                            f->openFolders = &openFolders;
                            parent->addSubItem (f);
                        }
                        else
                        {
                            parent->addSubItem (new Item (view, p.name, Icon::playlist, Source { Source::Kind::device, di, {}, p.id },
                                                          (int) p.trackIds.size()));
                        }
                    }
                };
                addChildren (d, 0);
                foldable (d, "device|" + dev.ex->volumeName);
                devs->addSubItem (d);
            }
            foldable (devs, "section|Dispositivos");
        root->addSubItem (devs);
        }

        // Keep the explorer folders the user had opened (sections open by themselves).
        juce::StringArray openDirs;
        std::function<void (juce::TreeViewItem*)> collect = [&] (juce::TreeViewItem* it)
        {
            for (int i = 0; it != nullptr && i < it->getNumSubItems(); ++i)
                if (auto* sub = dynamic_cast<Item*> (it->getSubItem (i)))
                {
                    if (sub->dir.isNotEmpty() && sub->isOpen()) openDirs.add (sub->dir);
                    collect (sub);
                }
        };
        collect (rootItem.get());

        // The item the browse knob stands on: found again in the rebuilt tree (the old one is deleted).
        juce::String focusedFolder;
        std::optional<Source> focusedSource;
        if (focused != nullptr) { focusedFolder = focused->folderKey; focusedSource = focused->source; }
        focused = nullptr;

        // Keep the scroll position: rebuilding must not jump the list back to the top.
        const auto scroll = tree.getViewport() != nullptr ? tree.getViewport()->getViewPosition() : juce::Point<int>();
        tree.setRootItem (nullptr);
        rootItem = std::move (root);
        tree.setRootItem (rootItem.get());
        restoreScroll = scroll;

        std::function<void (juce::TreeViewItem*)> reopen = [&] (juce::TreeViewItem* it)
        {
            for (int i = 0; it != nullptr && i < it->getNumSubItems(); ++i)
                if (auto* sub = dynamic_cast<Item*> (it->getSubItem (i)))
                {
                    if (sub->dir.isNotEmpty() && openDirs.contains (sub->dir)) sub->setOpen (true);   // lists its children
                    reopen (sub);
                }
        };
        reopen (rootItem.get());
        if (focusedFolder.isNotEmpty() || focusedSource.has_value())
            for (int i = 0; i < tree.getNumRowsInTree() && focused == nullptr; ++i)
                if (auto* it = dynamic_cast<Item*> (tree.getItemOnRow (i)))
                    if ((focusedFolder.isNotEmpty() && it->folderKey == focusedFolder)
                        || (focusedFolder.isEmpty() && focusedSource.has_value() && it->source.has_value() && *it->source == *focusedSource))
                        focused = it;
        if (auto* vp = tree.getViewport())
        {
            const auto pos = restoreScroll;
            juce::Component::SafePointer<SourceTree> self (this);
            vp->setViewPosition (pos);
            juce::MessageManager::callAsync ([self, pos] { if (self != nullptr) if (auto* v = self->tree.getViewport()) v->setViewPosition (pos); });
        }
    }

    void repaintAll() { tree.repaint(); }

    /** Controller browse knob on the sidebar: the next / previous list (playlists, folders…). */
    void step (int delta)
    {
        std::vector<Item*> items;
        int cur = -1;
        for (int i = 0; i < tree.getNumRowsInTree(); ++i)
            if (auto* it = dynamic_cast<Item*> (tree.getItemOnRow (i)); it != nullptr && (it->source.has_value() || it->folderStyle || it->section))
            {
                // Where the knob is: the folder or list it last stopped on, else the list being shown.
                if (focused != nullptr ? it == focused : (it->source.has_value() && *it->source == view.source)) cur = (int) items.size();
                items.push_back (it);
            }
        if (items.empty()) return;
        auto* next = items[(size_t) juce::jlimit (0, (int) items.size() - 1, cur < 0 ? 0 : cur + delta)];
        focused = next;
        if (next->source.has_value()) view.selectSource (*next->source);
        tree.scrollToKeepItemVisible (next);
        repaintAll();
    }

    /** Knob pushed on the sidebar: a folder opens or closes (to go into it, or past it); a closed device
        opens. True if it did (otherwise the push goes on to the track list). */
    bool openFocused()
    {
        Item* it = focused;
        if (it == nullptr)
            for (int i = 0; i < tree.getNumRowsInTree(); ++i)
                if (auto* x = dynamic_cast<Item*> (tree.getItemOnRow (i)); x != nullptr && x->source.has_value() && *x->source == view.source) it = x;
        if (it != nullptr && it->action) { it->action(); return true; }
        if (it == nullptr || ! it->mightContainSubItems()) return false;
        if (it->folderStyle || it->section) { it->setOpen (! it->isOpen()); repaintAll(); return true; }
        if (it->isOpen()) return false;
        it->setOpen (true);
        return true;
    }

    /** BACK: the folder / device under the knob opens or closes. */
    void toggleFocused()
    {
        Item* it = focused;
        if (it == nullptr)
            for (int i = 0; i < tree.getNumRowsInTree(); ++i)
                if (auto* x = dynamic_cast<Item*> (tree.getItemOnRow (i)); x != nullptr && x->source.has_value() && *x->source == view.source) it = x;
        if (it == nullptr || ! it->mightContainSubItems()) return;
        it->setOpen (! it->isOpen());
        repaintAll();
    }

    std::set<juce::String> openFolders;        // device playlist folders the user opened

    Item* focused = nullptr;
    LibraryView& view;
    juce::TreeView tree;
    std::unique_ptr<Item> rootItem;
    juce::String lastSignature;
    juce::Point<int> restoreScroll;
};

//==============================================================================
LibraryView::LibraryView (Library& l, AudioEngine& e, DeviceMonitor& d) : library (l), engine (e), devices (d)
{
    devices.addChangeListener (this);
    tree = std::make_unique<SourceTree> (*this);
    addAndMakeVisible (*tree);
    addAndMakeVisible (sidebarHandle);
    sidebarHandle.setTooltip ("Arrastrá para agrandar o achicar el panel"_u);
    sidebarHandle.onStart = [this] { dragStartWidth = sidebarWidth; };
    sidebarHandle.onDrag  = [this] (int dx) { setSidebarWidth (dragStartWidth + dx); };
    sidebarHandle.onEnd   = [this] { if (onSidebarResized) onSidebarResized(); };

    search.setTextToShowWhenEmpty (juce::String::fromUTF8 ("Buscar título, artista, género, BPM…   ⌘F"), colour (Col::textTertiary));
    search.setFont (font (Type::body));
    search.setIndents (28, 0);
    search.setJustification (juce::Justification::centredLeft);
    search.addListener (this);
    search.setBorder ({ 1, 1, 1, 28 });                  // room for the X at the end
    addAndMakeVisible (search);
    clearSearchBtn.setTooltip ("Borrar la búsqueda (Esc)"_u);
    clearSearchBtn.onClick = [this] { clearSearch(); search.grabKeyboardFocus(); };
    addChildComponent (clearSearchBtn);

    addAndMakeVisible (addFolderBtn);
    addAndMakeVisible (newListBtn);
    addFolderBtn.setTooltip ("Agregar una carpeta de música a la biblioteca"_u);
    newListBtn.setTooltip ("Crear una playlist");
    addFolderBtn.onClick = [this] { if (onAddFolder) onAddFolder(); };
    newListBtn.onClick = [this]
    {
        const int idx = library.createPlaylist ("Playlist " + juce::String ((int) library.playlists().size() + 1));
        selectSource ({ Source::Kind::playlist, idx, {} });
    };

    auto& h = table.getHeader();
    const int flags = juce::TableHeaderComponent::defaultFlags;
    h.addColumn ("",           colStatus,   34, 34, 34, juce::TableHeaderComponent::visible | juce::TableHeaderComponent::sortable);
    h.addColumn ("Título"_u,     colTitle,   260, 80, -1, flags);
    h.addColumn ("Artista",    colArtist,  190, 60, -1, flags);
    h.addColumn ("BPM",        colBpm,      62, 44, 90, flags);
    h.addColumn ("Key",        colKey,      48, 36, 80, flags);
    h.addColumn ("Tiempo",     colTime,     58, 44, 90, flags);
    h.addColumn ("Género"_u,     colGenre,   110, 50, -1, flags);
    h.addColumn ("Comentario", colComment, 160, 50, -1, flags);
    h.addColumn ("Análisis"_u,   colAnalysis, 84, 60, 120, flags);
    h.addColumn ("Agregado",   colAdded,    92, 60, 140, flags);
    h.addColumn ("Plays",      colPlays,    50, 40, 80, flags);
    h.setPopupMenuActive (true); // right-click header: choose visible columns
    h.setStretchToFitActive (false);
    h.setColumnVisible (colPlays, false);

    table.setRowHeight (Size::tableRow);
    addAndMakeVisible (textSizeBtn);
    textSizeBtn.setTooltip (juce::String::fromUTF8 ("Tamaño del texto de la lista (para verla de lejos)"));
    textSizeBtn.onClick = [this]
    {
        juce::PopupMenu m;
        m.addItem ("Texto normal", true, textSize == 0, [this] { setTextSize (0); });
        m.addItem ("Texto grande", true, textSize == 1, [this] { setTextSize (1); });
        m.addItem ("Texto muy grande", true, textSize == 2, [this] { setTextSize (2); });
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&textSizeBtn));
    };
    table.setHeaderHeight (Size::panelHeader);
    table.setMultipleSelectionEnabled (true);
    table.setColour (juce::ListBox::backgroundColourId, colour (Col::bgPanel));
    table.getViewport()->setScrollBarThickness (10);
    addAndMakeVisible (table);

    library.addChangeListener (this);
    rebuildRows();
}

LibraryView::~LibraryView()
{
    *alive = false;
    explorerPool.removeAllJobs (true, 2000);
    devices.removeChangeListener (this);
    library.removeChangeListener (this);
}

void LibraryView::setShowSidebar (bool s)
{
    showSidebar = s;
    tree->setVisible (s);
    resized();
}

void LibraryView::changeListenerCallback (juce::ChangeBroadcaster*)
{
    if (library.revision() != seenRevision || devices.revision() != seenDeviceRevision)
    {
        seenRevision = library.revision();
        seenDeviceRevision = devices.revision();
        if (source.kind == Source::Kind::device && ! juce::isPositiveAndBelow (source.index, (int) devices.devices().size()))
            source = {};
        tree->rebuildIfChanged();
        rebuildRows();
    }
    repaint (statusArea);
}

void LibraryView::clearSearch()
{
    clearSearchBtn.setVisible (false);
    if (search.getText().isEmpty()) return;
    search.setText ({}, false);
    if (source.kind == Source::Kind::computer) searchComputer ({});
    rebuildRows();
}

void LibraryView::selectSource (Source s)
{
    // Another folder or list (on screen or with the controller): the search starts over there.
    if (! (s == source) && search.getText().isNotEmpty())
    {
        search.setText ({}, false);
        clearSearchBtn.setVisible (false);
    }
    source = s;
    tree->repaintAll();
    if (s.kind == Source::Kind::explorer)      loadExplorerFolder (s.path);
    else if (s.kind == Source::Kind::computer) searchComputer (search.getText());
    rebuildRows();
    repaint (toolbarArea);
}

TrackPtr LibraryView::explorerTrack (const juce::File& f)
{
    if (auto t = library.find (f.getFullPathName())) return t;          // already in the collection
    auto& slot = explorerCache[f.getFullPathName()];
    if (slot == nullptr)
    {
        slot = std::make_shared<Track>();
        slot->file = f;
        const auto name = f.getFileNameWithoutExtension();
        if (name.contains (" - "))
        {
            slot->artist = name.upToFirstOccurrenceOf (" - ", false, false).trim();
            slot->title = name.fromFirstOccurrenceOf (" - ", false, false).trim();
        }
    }
    return slot;
}

void LibraryView::loadExplorerFolder (const juce::String& path)
{
    explorerShown = path;
    explorerTracks.clear();
    explorerBusy = true;
    const int gen = ++explorerGen;
    auto flag = alive;
    explorerPool.addJob ([this, flag, gen, path]
    {
        juce::Array<juce::File> files;
        for (const auto& e : juce::RangedDirectoryIterator (juce::File (path), false, "*", juce::File::findFiles))
            if (Library::isAudioFile (e.getFile()) && ! e.getFile().getFileName().startsWith ("."))
                files.add (e.getFile());
        std::sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b)
                   { return a.getFileName().compareNatural (b.getFileName()) < 0; });
        juce::MessageManager::callAsync ([this, flag, gen, files]
        {
            if (! *flag || gen != explorerGen) return;
            explorerTracks.clear();
            for (auto& f : files) explorerTracks.push_back (explorerTrack (f));
            explorerBusy = false;
            rebuildRows();
            readTags (explorerTracks, gen);
        });
    });
}

void LibraryView::searchComputer (const juce::String& text)
{
    computerQuery = text.trim();
    const int gen = ++explorerGen;
    const auto tokens = juce::StringArray::fromTokens (computerQuery.removeCharacters ("\"'*\\"), true);
    if (computerQuery.length() < 2 || tokens.isEmpty())
    {
        explorerTracks.clear();
        explorerBusy = false;
        rebuildRows();
        return;
    }
    explorerBusy = true;
    repaint();

    auto flag = alive;
   #if JUCE_MAC
    // The system search index macOS already keeps: audio files whose name, title or artist match every word.
    juce::String query = "kMDItemContentTypeTree == \"public.audio\"";
    for (auto& t : tokens)
        query << " && (kMDItemFSName == \"*" << t << "*\"cd || kMDItemTitle == \"*" << t << "*\"cd || kMDItemAuthors == \"*"
              << t << "*\"cd || kMDItemAlbum == \"*" << t << "*\"cd)";
    juce::StringArray args { "/usr/bin/mdfind", "-onlyin", juce::File::getSpecialLocation (juce::File::userHomeDirectory).getFullPathName() };
    for (auto& v : devices.volumes())
        args.addArray ({ "-onlyin", v.getFullPathName() });
    args.add (query);

    explorerPool.addJob ([this, flag, gen, args]
    {
        juce::Thread::sleep (250);                                        // still typing: search only the last text
        if (! *flag || gen != explorerGen) return;
        juce::ChildProcess p;
        juce::StringArray lines;
        if (p.start (args, juce::ChildProcess::wantStdOut))
            lines.addLines (p.readAllProcessOutput());
        juce::Array<juce::File> files;
        for (auto& l : lines)
        {
            if (files.size() >= 500) break;
            if (l.isEmpty() || l.contains ("/Library/") || l.contains ("/.Trash/") || l.contains (".app/") || l.contains ("/node_modules/"))
                continue;
            const juce::File f (l);
            if (Library::isAudioFile (f) && ! f.getFileName().startsWith ("."))
                files.add (f);
        }
   #else
    // No system index to ask: walk the usual music places and the external drives, matching file names.
    juce::Array<juce::File> roots;
    for (auto where : { juce::File::userMusicDirectory, juce::File::userDesktopDirectory, juce::File::userDocumentsDirectory })
        roots.addIfNotAlreadyThere (juce::File::getSpecialLocation (where));
    roots.addIfNotAlreadyThere (juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("Downloads"));
    for (auto& v : devices.volumes())
        roots.addIfNotAlreadyThere (v);
    juce::StringArray words;
    for (auto& t : tokens) words.add (t.toLowerCase());

    explorerPool.addJob ([this, flag, gen, roots, words]
    {
        juce::Thread::sleep (250);                                        // still typing: search only the last text
        juce::Array<juce::File> files;
        int visited = 0;
        for (auto& root : roots)
        {
            if (! root.isDirectory()) continue;
            for (const auto& e : juce::RangedDirectoryIterator (root, true, "*", juce::File::findFiles))
            {
                if (! *flag || gen != explorerGen) return;
                if (++visited > 200000 || files.size() >= 500) break;
                const auto f = e.getFile();
                if (! Library::isAudioFile (f) || f.getFileName().startsWith (".")) continue;
                const auto name = f.getFileName().toLowerCase();
                bool all = true;
                for (auto& w : words) if (! name.contains (w)) { all = false; break; }
                if (all) files.add (f);
            }
        }
        if (! *flag || gen != explorerGen) return;
   #endif
        std::sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b)
                   { return a.getFileName().compareNatural (b.getFileName()) < 0; });
        juce::MessageManager::callAsync ([this, flag, gen, files]
        {
            if (! *flag || gen != explorerGen) return;
            explorerTracks.clear();
            for (auto& f : files) explorerTracks.push_back (explorerTrack (f));
            explorerBusy = false;
            rebuildRows();
            readTags (explorerTracks, gen);
        });
    });
}

void LibraryView::readTags (std::vector<TrackPtr> list, int gen)
{
    std::vector<TrackPtr> todo;
    for (auto& t : list)
        if (library.find (t->path()) == nullptr && tagged.count (t->path()) == 0)
            todo.push_back (t);
    if (todo.empty()) return;
    for (auto& t : todo) tagged.insert (t->path());
    auto flag = alive;
    explorerPool.addJob ([this, flag, gen, todo]
    {
        std::vector<std::pair<TrackPtr, FileTags>> read;
        for (auto& t : todo)
        {
            if (! *flag) return;
            read.push_back ({ t, Metadata::read (t->file) });
            if (read.size() == 32 || &t == &todo.back())
            {
                juce::MessageManager::callAsync ([this, flag, gen, batch = std::move (read)]
                {
                    if (! *flag) return;
                    for (auto& [track, tags] : batch)
                    {
                        if (tags.title.isNotEmpty())  track->title = tags.title;
                        if (tags.artist.isNotEmpty()) track->artist = tags.artist;
                        track->album = tags.album;
                        track->genre = tags.genre;
                        track->comment = tags.comment;
                        track->key = tags.key;
                        if (tags.bpm > 0.0) track->bpm = tags.bpm;
                        track->duration = tags.durationSeconds;
                    }
                    if (gen == explorerGen) table.repaint();
                });
                read = {};
            }
        }
    });
}

juce::String LibraryView::sourceTitle() const
{
    switch (source.kind)
    {
        case Source::Kind::collection: return "Colección"_u;
        case Source::Kind::folder:     return library.folders()[source.index].getFileName();
        case Source::Kind::playlist:   return juce::isPositiveAndBelow (source.index, (int) library.playlists().size())
                                              ? library.playlists()[(size_t) source.index].name : juce::String ("Playlist");
        case Source::Kind::history:    return "Historial";
        case Source::Kind::historyDay: return "Historial · "_u + source.day;
        case Source::Kind::explorer:   return juce::File (source.path).getFileName().isNotEmpty() ? juce::File (source.path).getFileName() : source.path;
        case Source::Kind::computer:   return "Buscar en el equipo";
        case Source::Kind::drive:      { if (source.path == "*") return "Google Drive · todas las carpetas";
                                         const auto n = driveNames.find (source.path); return "Google Drive · " + (n != driveNames.end() ? n->second : juce::String()); }
        case Source::Kind::device:
        {
            if (! juce::isPositiveAndBelow (source.index, (int) devices.devices().size())) return "Dispositivo";
            const auto& ex = *devices.devices()[(size_t) source.index]->ex;
            for (auto& p : ex.playlists)
                if (p.id == source.sub) return ex.volumeName + " · "_u + p.name;
            return ex.volumeName + juce::String::fromUTF8 (" · Todas las pistas");
        }
    }
    return {};
}

void LibraryView::rebuildRows()
{
    std::vector<TrackPtr> out;

    switch (source.kind)
    {
        case Source::Kind::collection:
            out = library.tracks();
            break;
        case Source::Kind::folder:
        {
            const auto folder = library.folders()[source.index];
            for (auto& t : library.tracks())
                if (t->file.isAChildOf (folder)) out.push_back (t);
            break;
        }
        case Source::Kind::playlist:
            if (juce::isPositiveAndBelow (source.index, (int) library.playlists().size()))
                for (auto& p : library.playlists()[(size_t) source.index].paths)
                    if (auto t = library.find (p)) out.push_back (t);
            break;
        case Source::Kind::history:
        case Source::Kind::historyDay:
            for (auto it = library.history().rbegin(); it != library.history().rend(); ++it)
                if (source.kind == Source::Kind::history || it->time.formatted ("%Y-%m-%d") == source.day)
                {
                    if (auto t = library.find (it->path)) out.push_back (t);
                    else if (auto dt = devices.findByPath (it->path)) out.push_back (dt);
                }
            break;
        case Source::Kind::explorer:
        case Source::Kind::computer:
            out = explorerTracks;
            break;
        case Source::Kind::drive:
        {
            const bool everywhere = source.path == "*";
            if (search.getText().trim().isNotEmpty())
            {
                // Searching (this folder and everything under it, or every linked folder): done by
                // DriveSearch in the background; the screen only shows what it sends back.
                const auto key = source.path + "\n" + search.getText().trim() + "\n" + juce::String (driveIndexVersion);
                if (key != driveRequestedKey) requestDriveSearch (key);
                out = driveResults;
                break;
            }
            if (everywhere) break;                                   // the empty message says to type
            const auto root = driveRootFor (source.path);
            if (root.isNotEmpty()) driveEnsureIndex (root);
            if (auto found = driveListing.find (source.path); found != driveListing.end())
            {
                for (auto& e : found->second)
                    if (! e.folder) out.push_back (driveTrack (e));
            }
            else
                driveRequest (source.path);
            break;
        }
        case Source::Kind::device:
            if (juce::isPositiveAndBelow (source.index, (int) devices.devices().size()))
            {
                const auto& dev = *devices.devices()[(size_t) source.index];
                if (source.sub < 0)
                    out = dev.tracks;
                else
                    for (auto& p : dev.ex->playlists)
                        if (p.id == source.sub)
                            for (auto id : p.trackIds)
                                if (auto it = dev.byId.find (id); it != dev.byId.end()) out.push_back (it->second);
            }
            break;
    }

    // Search: every whitespace-separated token must match some field.
    const auto tokens = juce::StringArray::fromTokens (search.getText().toLowerCase(), true);
    if (! tokens.isEmpty() && source.kind != Source::Kind::computer      // the computer search already matched
        && source.kind != Source::Kind::drive)                           // and so did the Drive search
    {
        std::vector<TrackPtr> filtered;
        for (auto& t : out)
        {
            const auto hay = (t->title + " " + t->artist + " " + t->album + " " + t->genre + " " + t->comment + " " + t->displayKey() + " "
                              + t->file.getFileName() + " " + (t->bpm > 0 ? juce::String (t->bpm, 1) : juce::String())).toLowerCase();
            bool all = true;
            for (auto& tok : tokens)
                if (! hay.contains (tok)) { all = false; break; }
            if (all) filtered.push_back (t);
        }
        out = std::move (filtered);
    }

    if (sortColumn > 0)
    {
        auto key = [this] (const TrackPtr& a, const TrackPtr& b) -> int
        {
            switch (sortColumn)
            {
                case colTitle:    return a->displayTitle().compareNatural (b->displayTitle());
                case colArtist:   return a->artist.compareNatural (b->artist);
                case colBpm:      return a->bpm < b->bpm ? -1 : (a->bpm > b->bpm ? 1 : 0);
                case colKey:      return a->displayKey().compareNatural (b->displayKey());
                case colTime:     return a->duration < b->duration ? -1 : (a->duration > b->duration ? 1 : 0);
                case colGenre:    return a->genre.compareNatural (b->genre);
                case colComment:  return a->comment.compareNatural (b->comment);
                case colAnalysis: return (int) a->analysis - (int) b->analysis;
                case colAdded:    return a->added < b->added ? -1 : (a->added > b->added ? 1 : 0);
                case colPlays:    return a->playCount - b->playCount;
                default:          return 0;
            }
        };
        std::stable_sort (out.begin(), out.end(), [&] (const TrackPtr& a, const TrackPtr& b)
        {
            const int c = key (a, b);
            return sortForwards ? c < 0 : c > 0;
        });
    }

    rows = std::move (out);
    table.updateContent();
    table.repaint();
    repaint (statusArea);
}

void LibraryView::refresh()
{
    bool changed = false;
    for (int i = 0; i < AudioEngine::numDecks; ++i)
    {
        const auto t = engine.deck (i).getTrack();
        const auto p = t != nullptr ? t->file.getFullPathName() : juce::String();
        if (p != deckPaths[(size_t) i]) { deckPaths[(size_t) i] = p; changed = true; }
    }
    if (changed)
        table.repaint();

    // Status line updates (analysis progress) without rebuilding rows.
    const auto status = juce::String ((int) rows.size()) + "|" + juce::String (library.pendingAnalysisCount()) + "|"
                      + juce::String ((int) library.isScanning());
    if (status != lastStatus)
    {
        lastStatus = status;
        repaint (statusArea);
        table.repaint();
    }
}

//==============================================================================
void LibraryView::paintRowBackground (juce::Graphics& g, int row, int w, int h, bool selected)
{
    auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h);
    if (selected)
    {
        g.setColour (colour (Col::bgControl));
        g.fillRect (r);
        g.setColour (accent());
        g.fillRect (r.withWidth (2.0f));
    }
    else if (row % 2 == 1)
    {
        g.setColour (colour (Col::bgRaised).withAlpha (0.45f));
        g.fillRect (r);
    }
}

void LibraryView::paintCell (juce::Graphics& g, int row, int col, int w, int h, bool selected)
{
    auto cellFont = [this] (Type t, Weight wt = Weight::regular) { auto f = font (t, wt); return f.withHeight (f.getHeight() * textScale()); };
    if (! juce::isPositiveAndBelow (row, (int) rows.size()))
        return;

    const auto& t = rows[(size_t) row];
    auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h).reduced (8.0f, 0.0f);
    const bool missing = ! t->file.existsAsFile();
    const bool played = t->playCount > 0 && source.kind != Source::Kind::history && source.kind != Source::Kind::historyDay;
    const auto primary = missing ? colour (Col::textDisabled) : colour (played && ! selected ? Col::textSecondary : Col::textPrimary);
    const auto f = cellFont (Type::body);

    switch (col)
    {
        case colStatus:
        {
            // Loaded-on-deck marker takes priority, then missing file, then analysis state.
            for (int d = 0; d < AudioEngine::numDecks; ++d)
                if (deckPaths[(size_t) d] == t->path())
                {
                    auto b = juce::Rectangle<float> (14.0f, 14.0f).withCentre ({ (float) w * 0.5f, (float) h * 0.5f });
                    g.setColour (Theme::get().deckColour (d));
                    g.fillRoundedRectangle (b, 2.0f);
                    Text::draw (g, juce::String (d + 1), b, cellFont (Type::micro, Weight::bold), colour (Col::textOnAccent),
                                juce::Justification::centred, false);
                    return;
                }
            auto ic = juce::Rectangle<float> (12.0f, 12.0f).withCentre ({ (float) w * 0.5f, (float) h * 0.5f });
            if (missing)                                       Icons::draw (g, Icon::warning, ic, colour (Col::warning));
            else if (t->analysis == Track::Analysis::failed)   Icons::draw (g, Icon::error, ic, colour (Col::error));
            else if (t->analysis != Track::Analysis::done)     Icons::draw (g, Icon::history, ic, colour (Col::textTertiary));
            else if (played)                                   Icons::draw (g, Icon::check, ic, colour (Col::textTertiary));
            return;
        }
        case colTitle:   Text::draw (g, t->displayTitle(), r, cellFont (Type::body, Weight::medium), primary); return;
        case colArtist:  Text::draw (g, t->artist, r, f, primary); return;
        case colBpm:
            Text::drawTabular (g, t->bpm > 0 ? juce::String (t->bpm, 2) : juce::String ("—"_u), r, f,
                               t->bpm > 0 ? primary : colour (Col::textDisabled), juce::Justification::centredRight);
            return;
        case colKey:
        {
            const auto k = t->displayKey();
            if (k.isEmpty()) { Text::draw (g, "—"_u, r, f, colour (Col::textDisabled)); return; }
            // Harmonic hint: keys compatible with what's playing get a subtle accent.
            bool compatible = false;
            for (int d = 0; d < 2; ++d)
                if (auto dt = engine.deck (d).getTrack(); dt != nullptr && engine.deck (d).isPlaying()
                        && dt->file.getFullPathName() != t->path())
                    compatible = compatible || Analysis::camelotCompatible (dt->meta.key, k);
            Text::draw (g, k, r, cellFont (Type::body, compatible ? Weight::semibold : Weight::regular),
                        compatible ? colour (Col::play) : primary);
            return;
        }
        case colTime:    Text::drawTabular (g, durationText (t->duration), r, f, primary, juce::Justification::centredRight); return;
        case colGenre:   Text::draw (g, t->genre, r, f, colour (Col::textSecondary)); return;
        case colComment: Text::draw (g, t->comment, r, f, colour (Col::textSecondary)); return;
        case colAnalysis:
        {
            const auto c = t->analysis == Track::Analysis::done ? colour (Col::textTertiary)
                         : t->analysis == Track::Analysis::failed ? colour (Col::error) : colour (Col::warning);
            Text::draw (g, analysisText (t->analysis), r, cellFont (Type::label), c);
            return;
        }
        case colAdded:   Text::drawTabular (g, t->added.toMilliseconds() > 0 ? t->added.formatted ("%Y-%m-%d") : "—"_u, r, cellFont (Type::label), colour (Col::textTertiary)); return;
        case colPlays:   Text::drawTabular (g, juce::String (t->playCount), r, f, colour (Col::textSecondary), juce::Justification::centredRight); return;
        default: return;
    }
}

juce::String LibraryView::getCellTooltip (int row, int col)
{
    if (! juce::isPositiveAndBelow (row, (int) rows.size())) return {};
    const auto& t = rows[(size_t) row];
    if (! t->file.existsAsFile()) return "Archivo no encontrado: " + t->path();
    if (col == colStatus && t->isExternal()) return juce::String::fromUTF8 ("Pista de un pendrive exportado (solo lectura)");
    if (col == colKey && t->displayKey().isNotEmpty())
        return Analysis::camelotToMusical (t->displayKey()) + juce::String::fromUTF8 (" — verde: compatible armónicamente con lo que suena");
    if (col == colKey) return juce::String::fromUTF8 ("Tonalidad no detectada todavía");
    if (col == colStatus && t->analysis == Track::Analysis::failed) return "No se pudo analizar el archivo";
    return {};
}

void LibraryView::sortOrderChanged (int columnId, bool forwards)
{
    sortColumn = columnId == colStatus ? 0 : columnId;
    sortForwards = forwards;
    rebuildRows();
}

void LibraryView::cellDoubleClicked (int row, int, const juce::MouseEvent&)
{
    if (juce::isPositiveAndBelow (row, (int) rows.size()) && onLoadToDeck)
        onLoadToDeck (rows[(size_t) row], -1);
}

void LibraryView::browseFocusToggle()
{
    if (! showSidebar) { browseSidebar = false; return; }
    if (browseSidebar && tree->openFocused()) return;     // a closed device / folder: open it first
    browseSidebar = ! browseSidebar;
    if (! browseSidebar) tree->focused = nullptr;
    repaint();
}

void LibraryView::toggleFolder()
{
    if (! browseSidebar) return;
    tree->toggleFocused();
}

void LibraryView::moveSelection (int delta)
{
    if (browseSidebar && showSidebar) { tree->step (delta); return; }
    if (rows.empty()) return;
    const int cur = table.getSelectedRow();
    const int next = juce::jlimit (0, (int) rows.size() - 1, cur < 0 ? 0 : cur + delta);
    table.selectRow (next);
    table.scrollToEnsureRowIsOnscreen (next);
}

TrackPtr LibraryView::selectedTrack() const
{
    const int r = table.getSelectedRow();
    return juce::isPositiveAndBelow (r, (int) rows.size()) ? rows[(size_t) r] : nullptr;
}

void LibraryView::returnKeyPressed (int row)
{
    if (juce::isPositiveAndBelow (row, (int) rows.size()) && onLoadToDeck)
        onLoadToDeck (rows[(size_t) row], -1);
}

void LibraryView::browseTracks()
{
    if (! browseSidebar) return;
    browseSidebar = false;
    tree->focused = nullptr;
    tree->repaintAll();
    repaint();
}

void LibraryView::cellClicked (int row, int, const juce::MouseEvent& e)
{
    browseTracks();                                     // a song was touched: the knob moves through the songs
    if (e.mods.isPopupMenu())
        showRowMenu (row);
}

juce::var LibraryView::getDragSourceDescription (const juce::SparseSet<int>& selected)
{
    juce::StringArray paths;
    for (int i = 0; i < selected.size(); ++i)
        if (juce::isPositiveAndBelow (selected[i], (int) rows.size()))
            paths.add (rows[(size_t) selected[i]]->path());
    return paths.isEmpty() ? juce::var() : juce::var ("track:" + paths.joinIntoString ("\n"));
}

std::vector<TrackPtr> LibraryView::selectedTracks() const
{
    std::vector<TrackPtr> sel;
    for (int i = 0; i < table.getNumSelectedRows(); ++i)
        if (juce::isPositiveAndBelow (table.getSelectedRow (i), (int) rows.size()))
            sel.push_back (rows[(size_t) table.getSelectedRow (i)]);
    return sel;
}

void LibraryView::showRowMenu (int row)
{
    if (! juce::isPositiveAndBelow (row, (int) rows.size())) return;
    if (! table.isRowSelected (row)) table.selectRow (row);

    std::vector<TrackPtr> sel;
    for (int i = 0; i < table.getNumSelectedRows(); ++i)
        if (juce::isPositiveAndBelow (table.getSelectedRow (i), (int) rows.size()))
            sel.push_back (rows[(size_t) table.getSelectedRow (i)]);
    juce::StringArray paths;
    for (auto& t : sel) if (! t->isExternal()) paths.add (t->path());

    const auto t = rows[(size_t) row];
    juce::PopupMenu m;
    m.addItem ("Cargar en Deck 1", [this, t] { if (onLoadToDeck) onLoadToDeck (t, 0); });
    m.addItem ("Cargar en Deck 2", [this, t] { if (onLoadToDeck) onLoadToDeck (t, 1); });
    if (t->isDrive())
    {
        // A song in Google Drive: played from a temporary copy; kept only when added to the collection.
        std::vector<TrackPtr> fromDrive;
        for (auto& x : sel) if (x->isDrive()) fromDrive.push_back (x);
        m.addSeparator();
        m.addItem (juce::String::fromUTF8 ("Agregar a la colección (descargar)"), [this, fromDrive] { driveSaveToCollection (fromDrive); });
        m.showMenuAsync ({});
        return;
    }
    if (onAddToAutoMix)
        m.addItem ("Agregar a AUTOMIX", [this, sel] { onAddToAutoMix (sel); });
    m.addSeparator();

    juce::PopupMenu lists;
    for (int i = 0; i < (int) library.playlists().size(); ++i)
        lists.addItem (library.playlists()[(size_t) i].name, [this, i, paths] { library.addToPlaylist (i, paths); });
    if (library.playlists().empty())
        lists.addItem ("No hay playlists", false, false, nullptr);
    m.addSubMenu ("Agregar a playlist", lists);

    if (source.kind == Source::Kind::playlist)
        m.addItem ("Quitar de esta playlist", [this, paths] { library.removeFromPlaylist (source.index, paths); });

    m.addItem ("Volver a analizar (BPM y grilla)", [this, sel] { if (onReanalyse) onReanalyse (sel); });
    m.addItem ("Mostrar en Finder", [t] { t->file.revealToUser(); });
    m.showMenuAsync ({});
}

//==============================================================================
void LibraryView::resized()
{
    const ControlLayout::Scope controlLayout (*this, "library");
    auto r = getLocalBounds();
    if (showSidebar)
    {
        sidebarArea = r.removeFromLeft (juce::jmin (sidebarWidth, juce::jmax (minSidebar, getWidth() - 300)));
        auto sb = sidebarArea;
        auto top = sb.removeFromTop (34).reduced (Space::sm, 6);
        const int bw = (top.getWidth() - Space::xs) / 2;
        addFolderBtn.setBounds (top.removeFromLeft (bw));
        newListBtn.setBounds (top.removeFromRight (bw));
        tree->setBounds (sb.reduced (Space::sm, 0));
        r.removeFromLeft (1);
        sidebarHandle.setBounds (sidebarArea.getRight() - 3, sidebarArea.getY(), 7, sidebarArea.getHeight());
    }
    else
    {
        sidebarArea = {};
    }
    addFolderBtn.setVisible (showSidebar);
    sidebarHandle.setVisible (showSidebar);
    newListBtn.setVisible (showSidebar);

    toolbarArea = r.removeFromTop (34);
    statusArea = r.removeFromBottom (20);
    auto tb = toolbarArea.reduced (Space::md, 5);
    textSizeBtn.setBounds (tb.removeFromRight (40));
    tb.removeFromRight (Space::xs);
    // The search keeps a usable width; the source title takes what is left, or none in a narrow panel.
    int searchW = juce::jlimit (juce::jmin (200, tb.getWidth()), 420, tb.getWidth() / 2);
    if (tb.getWidth() - searchW < 90) searchW = tb.getWidth();
    search.setBounds (tb.removeFromRight (searchW));
    clearSearchBtn.setBounds (search.getBounds().removeFromRight (search.getHeight()).reduced (3));
    table.setBounds (r);
}

void LibraryView::setTextSize (int s)
{
    textSize = juce::jlimit (0, 2, s);
    table.setRowHeight (juce::roundToInt ((float) Size::tableRow * textScale()));
    table.repaint();
    if (onSidebarResized) onSidebarResized();          // saved with the other library settings
}

void LibraryView::paint (juce::Graphics& g)
{
    g.fillAll (colour (Col::bgPanel));


    // Toolbar: current source title
    auto tb = toolbarArea.reduced (Space::md, 0).toFloat();
    const float titleW = (float) search.getX() - tb.getX() - (float) Space::sm;
    if (titleW > 40.0f)
        Text::draw (g, sourceTitle(), tb.removeFromLeft (titleW), font (Type::title, Weight::semibold), colour (Col::textPrimary));

    // Search icon inside the field
    const auto sb = search.getBounds().toFloat();
    Icons::draw (g, Icon::search, juce::Rectangle<float> (sb.getX() + 8.0f, sb.getCentreY() - 6.0f, 12.0f, 12.0f), colour (Col::textTertiary));

    // Status line
    auto st = statusArea.toFloat().reduced (Space::md, 0);
    g.setColour (colour (Col::line));
    g.fillRect (statusArea.withHeight (1));
    juce::String left = juce::String ((int) rows.size()) + " pistas";
    if (search.getText().isNotEmpty())
        left << "  ·  filtro: \""_u << search.getText() << "\"";
    Text::draw (g, left, st, font (Type::label), colour (Col::textTertiary));

    juce::String right = dropStatus.isNotEmpty() ? dropStatus : driveStatus.isNotEmpty() ? driveStatus : devices.lastError();
    if (right.isEmpty())
    {
        if (library.isScanning()) right << juce::String::fromUTF8 ("Escaneando carpetas…   ");
        if (library.pendingAnalysisCount() > 0) right << "Analizando BPM: " << library.pendingAnalysisCount() << " en cola";
    }
    if (right.isNotEmpty())
        Text::draw (g, right, st, font (Type::label, Weight::medium), colour (Col::warning), juce::Justification::centredRight);
}

void LibraryView::paintOverChildren (juce::Graphics& g)
{
    if (fileDragOver)
    {
        g.setColour (accent().withAlpha (0.12f));
        g.fillRect (getLocalBounds());
        g.setColour (accent());
        g.drawRect (getLocalBounds(), 2);
        Text::draw (g, source.kind == Source::Kind::playlist ? juce::String::fromUTF8 ("Soltá para agregar a la colección y a esta playlist")
                                                             : juce::String::fromUTF8 ("Soltá para agregar a la colección"),
                    getLocalBounds().toFloat(), font (Type::title, Weight::semibold), colour (Col::textPrimary), juce::Justification::centred);
        return;
    }
    // The controller's browse knob moves through the sidebar: an accent frame around it.
    if (showSidebar && browseSidebar)
    {
        g.setColour (accent().withAlpha (0.8f));
        g.drawRoundedRectangle (sidebarArea.toFloat().reduced (1.0f), 4.0f, 1.5f);
    }

    auto emptyArea = table.getBounds().toFloat().withTrimmedTop ((float) Size::panelHeader);
    if (source.kind == Source::Kind::drive)
    {
        if (! rows.empty()) return;
        const auto root = driveRootFor (source.path);
        const bool searching = search.getText().trim().isNotEmpty();
        bool anyIndexing = false;
        if (drive != nullptr && source.path == "*")
            for (auto& f : drive->folders()) anyIndexing = anyIndexing || drive->isIndexing (f.id);
        const juce::String msg = source.path == "*" && ! searching ? juce::String::fromUTF8 ("Escribí arriba para buscar en todas tus carpetas de Google Drive (y sus subcarpetas)")
                               : searching && driveSearchWaiting && ! anyIndexing ? juce::String::fromUTF8 ("Buscando…")
                               : source.path == "*" && anyIndexing ? juce::String::fromUTF8 ("Buscando en todas las carpetas… ") + juce::String (driveIndexFound) + juce::String::fromUTF8 (" canciones revisadas")
                               : source.path == "*" ? juce::String::fromUTF8 ("No se encontró nada en tus carpetas de Google Drive")
                               : searching && drive != nullptr && drive->isIndexing (root)
                                   ? juce::String::fromUTF8 ("Buscando en todas las subcarpetas… ") + juce::String (driveIndexFound) + juce::String::fromUTF8 (" canciones revisadas")
                               : searching && driveError.isEmpty() ? juce::String::fromUTF8 ("No se encontró nada en esta carpeta ni en sus subcarpetas")
                               : driveListing_pending.count (source.path) ? juce::String::fromUTF8 ("Cargando la carpeta de Google Drive…")
                               : driveError.isNotEmpty() ? driveError
                               : juce::String::fromUTF8 ("No hay canciones en esta carpeta (abrí las subcarpetas a la izquierda)");
        Text::draw (g, msg, emptyArea, font (Type::body), colour (Col::textTertiary), juce::Justification::centred);
        return;
    }
    if (source.kind == Source::Kind::computer || source.kind == Source::Kind::explorer)
    {
        if (! rows.empty()) return;
        const juce::String msg = explorerBusy ? juce::String::fromUTF8 ("Buscando…")
                               : source.kind == Source::Kind::explorer ? juce::String::fromUTF8 ("No hay canciones en esta carpeta (abrí las subcarpetas a la izquierda)")
                               : computerQuery.length() < 2 ? juce::String::fromUTF8 ("Escribí arriba el nombre de una canción o artista para buscarla en todo el equipo")
                               : juce::String::fromUTF8 ("No se encontró nada en el equipo con «") + computerQuery + juce::String::fromUTF8 ("»");
        Text::draw (g, msg, emptyArea, font (Type::body), colour (Col::textTertiary), juce::Justification::centred);
        return;
    }
    if (library.tracks().empty() && ! library.isScanning() && source.kind == Source::Kind::collection)
    {
        auto empty = emptyArea;
        Text::draw (g, juce::String::fromUTF8 ("La biblioteca está vacía. Agregá una carpeta de música con «+ Carpeta» o arrastrá archivos a un deck."),
                    empty, font (Type::body), colour (Col::textTertiary), juce::Justification::centred);
    }
}

//==============================================================================
void LibraryView::setDrive (GoogleDrive* d)
{
    drive = d;
    driveSearcher = d != nullptr ? std::make_unique<DriveSearch> (*d) : nullptr;
    if (d != nullptr)
        d->onIndexChanged = [this, alive = std::weak_ptr<bool> (alive)] (const juce::String&)
        {
            if (alive.expired()) return;
            ++driveIndexVersion;                                    // an index arrived from the disk: search again
            tree->rebuildIfChanged();
            if (source.kind == Source::Kind::drive) rebuildRows();
        };
    tree->rebuild();
}

void LibraryView::requestDriveSearch (const juce::String& key)
{
    if (driveSearcher == nullptr || drive == nullptr) return;
    driveRequestedKey = key;
    std::vector<DriveSearch::Root> roots;
    if (source.path == "*")
    {
        for (auto& f : drive->folders())
        {
            driveEnsureIndex (f.id);
            roots.push_back ({ f.id, f.name, f.id });
        }
    }
    else if (const auto root = driveRootFor (source.path); root.isNotEmpty())
    {
        driveEnsureIndex (root);
        juce::String name;
        for (auto& f : drive->folders()) if (f.id == root) name = f.name;
        roots.push_back ({ root, name, source.path });
    }
    driveSearchWaiting = true;
    driveSearcher->request (search.getText().trim(), std::move (roots),
        [this, key, alive = std::weak_ptr<bool> (alive)] (DriveSearch::Result r)
        {
            if (alive.expired() || key != driveRequestedKey) return;
            driveSearchWaiting = r.waiting;
            driveResultsTotal = r.total;
            driveResults.clear();
            driveResults.reserve (r.hits.size());
            for (auto& h : r.hits)
            {
                auto t = driveTrack (h.entry);
                t->comment = h.path;
                driveResults.push_back (t);
            }
            driveStatus = r.total > DriveSearch::maxHits
                            ? juce::String::fromUTF8 ("Google Drive: ") + juce::String (r.total) + juce::String::fromUTF8 (" resultados; se muestran los primeros ")
                                  + juce::String (DriveSearch::maxHits) + juce::String::fromUTF8 (". Escribí algo más para afinar.")
                            : juce::String();
            if (source.kind == Source::Kind::drive) rebuildRows();
            repaint();
        });
}

void LibraryView::driveRequest (const juce::String& folderId)
{
    if (drive == nullptr || folderId.isEmpty() || ! driveListing_pending.insert (folderId).second) return;
    repaint();
    drive->list (folderId, [this, folderId, alive = std::weak_ptr<bool> (alive)] (std::vector<GoogleDrive::Entry> entries, juce::String err)
    {
        if (alive.expired()) return;
        driveListing_pending.erase (folderId);
        driveError = err;
        if (err.isEmpty()) driveListing[folderId] = std::move (entries);
        tree->rebuildIfChanged();
        if (source.kind == Source::Kind::drive && source.path == folderId) rebuildRows();
        repaint();
    });
}

juce::String LibraryView::driveRootFor (const juce::String& folderId)
{
    if (drive == nullptr || folderId.isEmpty()) return {};
    for (auto& f : drive->folders())
        if (f.id == folderId) return f.id;
    for (auto& f : drive->folders())
        if (const auto idx = drive->index (f.id); idx != nullptr && idx->folders.count (folderId)) return f.id;
    // A sub-folder opened before its index exists: walk up the listings already loaded.
    for (auto& f : drive->folders())
    {
        std::vector<juce::String> stack { f.id };
        std::set<juce::String> seen;
        while (! stack.empty())
        {
            const auto id = stack.back(); stack.pop_back();
            if (! seen.insert (id).second) continue;
            if (auto it = driveListing.find (id); it != driveListing.end())
                for (auto& e : it->second)
                    if (e.folder) { if (e.id == folderId) return f.id; stack.push_back (e.id); }
        }
    }
    return {};
}

void LibraryView::driveEnsureIndex (const juce::String& rootId, bool force)
{
    if (drive == nullptr || ! drive->canRead() || drive->isIndexing (rootId)) return;
    const auto idx = drive->index (rootId);
    constexpr juce::int64 hours = 6;
    const auto now = juce::Time::currentTimeMillis();
    if (! force && idx != nullptr && now - idx->builtAt < hours * 3600 * 1000) return;
    if (! force)
        if (auto f = driveIndexFailed.find (rootId); f != driveIndexFailed.end() && now - f->second < 60 * 1000) return;
    driveIndexFound = 0;
    drive->buildIndex (rootId,
        [this, alive = std::weak_ptr<bool> (alive)] (int found)
        {
            if (alive.expired()) return;
            driveIndexFound = found;
            if (source.kind == Source::Kind::drive)
            {
                // Results so far, every few seconds: re-searching hundreds of thousands of names on
                // each partial index would keep the screen (and the decks' loading) waiting.
                const auto now = juce::Time::getMillisecondCounterHiRes();
                if (search.getText().trim().isNotEmpty() && now - driveLastPartial > 3000.0) { driveLastPartial = now; ++driveIndexVersion; rebuildRows(); }
                repaint();
            }
        },
        [this, rootId, alive = std::weak_ptr<bool> (alive)] (juce::String err)
        {
            if (alive.expired()) return;
            if (err.isNotEmpty()) { driveStatus = "Google Drive: " + err; driveIndexFailed[rootId] = juce::Time::currentTimeMillis(); }
            else driveIndexFailed.erase (rootId);
            if (driveFolderToSave.isNotEmpty() && driveRootFor (driveFolderToSave) == rootId)
            {
                const auto id = std::exchange (driveFolderToSave, {});
                if (err.isEmpty()) driveSaveFolder (id);
            }
            if (source.kind == Source::Kind::drive) rebuildRows();
            repaint();
        });
}

TrackPtr LibraryView::driveTrack (const GoogleDrive::Entry& e)
{
    auto& slot = driveTracks[e.id];
    if (slot == nullptr)
    {
        slot = std::make_shared<Track>();
        slot->driveId = e.id;
        slot->driveSize = e.size;
        slot->file = GoogleDrive::cacheFolder().getChildFile (e.id + "_" + juce::File::createLegalFileName (e.name));
        const auto name = e.name.upToLastOccurrenceOf (".", false, false);
        if (name.contains (" - "))
        {
            slot->artist = name.upToFirstOccurrenceOf (" - ", false, false).trim();
            slot->title = name.fromFirstOccurrenceOf (" - ", false, false).trim();
        }
        else
            slot->title = name;
    }
    return slot;
}

void LibraryView::driveConnect()
{
    if (drive == nullptr) return;
    auto start = [this]
    {
        driveStatus = juce::String::fromUTF8 ("Google Drive: iniciá sesión en el navegador…");
        repaint (statusArea);
        drive->signIn ([this, alive = std::weak_ptr<bool> (alive)] (juce::String err)
        {
            if (alive.expired()) return;
            driveStatus = err.isEmpty() ? juce::String::fromUTF8 ("Google Drive conectado") + (drive->account().isNotEmpty() ? " (" + drive->account() + ")" : juce::String())
                                        : "Google Drive: " + err;
            tree->rebuild();
            repaint();
        });
    };
    if (drive->hasClient()) { start(); return; }

    // First time: the OAuth client of the Google Cloud project (see the guide in the help).
    auto* w = new juce::AlertWindow (juce::String::fromUTF8 ("Conectar Google Drive"),
                                     juce::String::fromUTF8 ("Pegá el ID de cliente y el secreto de cliente de OAuth (aplicación de escritorio) de tu proyecto de Google Cloud. Se piden una sola vez."),
                                     juce::MessageBoxIconType::NoIcon);
    w->addTextEditor ("id", {}, juce::String::fromUTF8 ("ID de cliente"));
    w->addTextEditor ("secret", {}, juce::String::fromUTF8 ("Secreto de cliente"));
    w->addButton ("Conectar", 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton ("Cancelar", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create ([this, w, start] (int r)
    {
        if (r == 1 && w->getTextEditorContents ("id").trim().isNotEmpty())
        {
            drive->setClient (w->getTextEditorContents ("id"), w->getTextEditorContents ("secret"));
            start();
        }
    }), true);
}

void LibraryView::driveAddFolder()
{
    if (drive == nullptr) return;
    auto* w = new juce::AlertWindow (juce::String::fromUTF8 ("Agregar carpetas de Google Drive"),
                                     juce::String::fromUTF8 ("Pegá el enlace de la carpeta (tuya o compartida con vos), o un mensaje entero con varios enlaces: "
                                                             "se agregan todas. También sirven los enlaces acortados (TinyURL, bit.ly…)."),
                                     juce::MessageBoxIconType::NoIcon);
    w->addTextEditor ("link", {}, "Enlaces");
    if (auto* ed = w->getTextEditor ("link"))
    {
        ed->setMultiLine (true, true);
        ed->setReturnKeyStartsNewLine (true);
        ed->setSize (ed->getWidth(), 120);
    }
    w->addButton ("Agregar", 1);
    w->addButton ("Cancelar", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create ([this, w] (int r)
    {
        if (r != 1) return;
        auto links = GoogleDrive::linksIn (w->getTextEditorContents ("link"));
        if (links.isEmpty()) links.add (w->getTextEditorContents ("link").trim());      // a bare folder id
        // Drive's own pages that are not a folder (e.g. "Compartidos conmigo") are skipped.
        for (int i = links.size(); --i >= 0;)
            if (links[i].containsIgnoreCase ("drive.google.com") && GoogleDrive::idFromAddress (links[i]).isEmpty())
                links.remove (i);
        if (links.isEmpty()) { driveStatus = juce::String::fromUTF8 ("Google Drive: no encontré enlaces de carpetas"); repaint (statusArea); return; }

        struct Batch { int left = 0, added = 0; juce::StringArray errors; size_t before = 0; };
        auto batch = std::make_shared<Batch>();
        batch->left = links.size();
        batch->before = drive->folders().size();
        driveStatus = juce::String::fromUTF8 ("Google Drive: buscando ") + juce::String (links.size())
                    + (links.size() == 1 ? juce::String::fromUTF8 (" carpeta…") : juce::String::fromUTF8 (" carpetas…"));
        repaint (statusArea);
        for (auto& link : links)
            drive->linkFolder (link, [this, batch, link, alive = std::weak_ptr<bool> (alive)] (juce::String err)
            {
                if (alive.expired()) return;
                if (err.isNotEmpty()) batch->errors.add (link + ": " + err);
                if (--batch->left > 0) return;
                const auto added = (int) drive->folders().size() - (int) batch->before;
                driveStatus = batch->errors.isEmpty()
                                ? (added == 1 ? juce::String::fromUTF8 ("Carpeta de Google Drive agregada")
                                              : juce::String::fromUTF8 ("Google Drive: ") + juce::String (added) + juce::String::fromUTF8 (" carpetas agregadas"))
                                : juce::String::fromUTF8 ("Google Drive: ") + juce::String (added) + juce::String::fromUTF8 (" agregadas; no se pudo con ")
                                      + juce::String (batch->errors.size()) + " (" + batch->errors[0] + ")";
                tree->rebuild();
                if (added > 0)
                {
                    Source s; s.kind = Source::Kind::drive; s.path = added > 1 ? juce::String ("*") : drive->folders().back().id;
                    selectSource (s);
                }
                repaint();
            });
    }), true);
}

void LibraryView::driveSaveToCollection (const std::vector<TrackPtr>& songs)
{
    if (drive == nullptr || songs.empty()) return;
    const auto folder = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("OpenMix").getChildFile ("Google Drive");
    folder.createDirectory();
    if (! library.folders().contains (folder)) library.addFolder (folder);       // the collection watches where they go
    auto remaining = std::make_shared<int> ((int) songs.size());
    for (auto& t : songs)
    {
        const auto dest = folder.getChildFile (t->file.getFileName().fromFirstOccurrenceOf ("_", false, false));
        auto finished = [this, dest, remaining, alive = std::weak_ptr<bool> (alive)] (bool ok, juce::String err)
        {
            if (alive.expired()) return;
            if (ok) library.addFile (dest);
            driveStatus = --(*remaining) > 0 ? juce::String::fromUTF8 ("Google Drive: descargando a la colección… faltan ") + juce::String (*remaining)
                        : ok ? juce::String::fromUTF8 ("Listo: agregado a la colección (Música › OpenMix › Google Drive)")
                             : "Google Drive: " + err;
            repaint (statusArea);
        };
        if (dest.existsAsFile()) { finished (true, {}); continue; }
        if (t->file.existsAsFile() && t->file.copyFileTo (dest)) { finished (true, {}); continue; }   // already played: its copy
        drive->download (t->driveId, dest, {}, finished);
    }
    driveStatus = juce::String::fromUTF8 ("Google Drive: descargando a la colección…");
    repaint (statusArea);
}

void LibraryView::driveSaveFolder (const juce::String& folderId)
{
    if (drive == nullptr) return;
    const auto root = driveRootFor (folderId);
    const auto idx = root.isNotEmpty() ? drive->index (root) : nullptr;
    if (root.isEmpty() || idx == nullptr || idx->builtAt == 0 || drive->isIndexing (root))
    {
        // First the whole tree, so the sub-folders come too.
        driveFolderToSave = folderId;
        driveStatus = juce::String::fromUTF8 ("Google Drive: revisando las subcarpetas antes de descargar…");
        if (root.isNotEmpty() && ! drive->isIndexing (root)) driveEnsureIndex (root, true);
        repaint();
        return;
    }

    struct Item { juce::String id; juce::File dest; };
    const auto name = [&]
    {
        if (auto n = driveNames.find (folderId); n != driveNames.end()) return n->second;
        if (auto f = idx->folders.find (folderId); f != idx->folders.end()) return f->second.second;
        return juce::String ("Google Drive");
    }();
    const auto base = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("OpenMix").getChildFile ("Google Drive")
                          .getChildFile (juce::File::createLegalFileName (name));
    auto items = std::make_shared<std::vector<Item>>();
    juce::int64 bytes = 0;
    for (auto& [e, parent] : idx->files)
        if (parent == folderId || idx->contains (parent, folderId))
        {
            auto dir = base;
            for (auto& part : juce::StringArray::fromTokens (idx->pathOf (parent, folderId), "/", {}))
                if (part.trim().isNotEmpty()) dir = dir.getChildFile (juce::File::createLegalFileName (part.trim()));
            items->push_back ({ e.id, dir.getChildFile (juce::File::createLegalFileName (e.name)) });
            bytes += e.size;
        }
    if (items->empty()) { driveStatus = juce::String::fromUTF8 ("Google Drive: no hay canciones en esa carpeta"); repaint(); return; }

    const auto size = bytes > 1024LL * 1024 * 1024 ? juce::String ((double) bytes / (1024.0 * 1024.0 * 1024.0), 1) + " GB"
                                                   : juce::String ((int) (bytes / (1024 * 1024))) + " MB";
    const auto text = juce::String::fromUTF8 ("Se van a descargar ") + juce::String ((int) items->size()) + juce::String::fromUTF8 (" canciones (") + size
                    + juce::String::fromUTF8 (") a Música › OpenMix › Google Drive › ") + name
                    + juce::String::fromUTF8 (", con sus subcarpetas. Va a quedar en Colección › Carpetas.");
    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, juce::String::fromUTF8 ("Agregar a la colección"), text,
                                        "Descargar", "Cancelar", nullptr,
        juce::ModalCallbackFunction::create ([this, items, base, alive = std::weak_ptr<bool> (alive)] (int r)
        {
            if (r != 1 || alive.expired()) return;
            base.createDirectory();
            library.addFolder (base);
            tree->rebuild();
            auto remaining = std::make_shared<int> ((int) items->size());
            auto failed = std::make_shared<int> (0);
            for (auto& it : *items)
            {
                const auto dest = it.dest;
                auto finished = [this, dest, remaining, failed, base, alive] (bool ok, juce::String)
                {
                    if (alive.expired()) return;
                    if (ok) library.addFile (dest); else ++*failed;
                    driveStatus = --(*remaining) > 0 ? juce::String::fromUTF8 ("Google Drive: descargando la carpeta… faltan ") + juce::String (*remaining)
                                : *failed == 0 ? juce::String::fromUTF8 ("Listo: la carpeta está en Colección › Carpetas (") + base.getFileName() + ")"
                                               : juce::String::fromUTF8 ("Carpeta descargada; ") + juce::String (*failed) + juce::String::fromUTF8 (" canciones no se pudieron bajar");
                    repaint (statusArea);
                };
                if (dest.existsAsFile()) { finished (true, {}); continue; }
                dest.getParentDirectory().createDirectory();
                drive->download (it.id, dest, {}, finished, true);
            }
            driveStatus = juce::String::fromUTF8 ("Google Drive: descargando la carpeta…");
            repaint (statusArea);
        }));
}

//==============================================================================
bool LibraryView::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (auto& f : files)
        if (juce::File (f).isDirectory() || Library::isAudioFile (juce::File (f)))
            return true;
    return false;
}

void LibraryView::filesDropped (const juce::StringArray& files, int, int)
{
    fileDragOver = false;
    juce::StringArray added;
    int folders = 0, skipped = 0;
    const bool toPlaylist = source.kind == Source::Kind::playlist;
    auto addSong = [&] (const juce::File& f)
    {
        if (! Library::isAudioFile (f) || f.getFileName().startsWith (".")) { ++skipped; return; }
        if (auto t = library.addFile (f)) added.add (t->file.getFullPathName());
        else ++skipped;
    };
    for (auto& path : files)
    {
        const juce::File f (path);
        if (f.isDirectory())
        {
            ++folders;
            if (toPlaylist)                       // the playlist gets the folder's songs
            {
                int n = 0;
                for (const auto& e : juce::RangedDirectoryIterator (f, true, "*", juce::File::findFiles))
                {
                    if (++n > 20000) break;
                    if (Library::isAudioFile (e.getFile()) && ! e.getFile().getFileName().startsWith (".")) addSong (e.getFile());
                }
            }
            library.addFolder (f);                // watched: new songs in it come in too
        }
        else
            addSong (f);
    }
    if (toPlaylist && ! added.isEmpty())
        library.addToPlaylist (source.index, added);

    juce::String note;
    if (! added.isEmpty()) note << added.size() << (added.size() == 1 ? juce::String::fromUTF8 (" tema agregado") : juce::String::fromUTF8 (" temas agregados"));
    if (folders > 0 && ! toPlaylist) note << (note.isEmpty() ? "" : "  ·  ") << folders << (folders == 1 ? juce::String::fromUTF8 (" carpeta agregada (se está escaneando)") : juce::String::fromUTF8 (" carpetas agregadas (se están escaneando)"));
    if (skipped > 0) note << (note.isEmpty() ? "" : "  ·  ") << skipped << juce::String::fromUTF8 (" no son audio");
    dropStatus = note;
    repaint();
    juce::Component::SafePointer<LibraryView> safe (this);
    juce::Timer::callAfterDelay (8000, [safe, note]
    {
        if (safe != nullptr && safe->dropStatus == note) { safe->dropStatus.clear(); safe->repaint(); }
    });
}

} // namespace om
