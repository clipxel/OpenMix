#include "Engine/BeatThis.h"
#include "Engine/SincResampler.h"
#include <juce_gui_extra/juce_gui_extra.h>
#include "MainComponent.h"
#include "Common/Performance.h"
#include "UI/Theme/LookAndFeel.h"
#include "Library/Library.h"
#include "Library/GoogleDrive.h"
#include "Tests/SelfTest.h"
#include "Control/MappingImport.h"
#include "Common/Updater.h"
#include <iostream>
#include <exception>
#if JUCE_MAC
 #include <IOKit/pwr_mgt/IOPMLib.h>
#elif JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#endif

#if JUCE_WINDOWS
/** Command-line diagnostics on Windows: a crash prints what failed and where (module + offset),
    so a CI log says more than an exit code. */
static LONG WINAPI reportCrash (EXCEPTION_POINTERS* e)
{
    char module[MAX_PATH] = "?";
    HMODULE h = nullptr;
    const auto addr = e->ExceptionRecord->ExceptionAddress;
    if (GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR) addr, &h))
        GetModuleFileNameA (h, module, MAX_PATH);
    std::cout << std::endl << "CRASH: excepcion 0x" << std::hex << e->ExceptionRecord->ExceptionCode
              << " en " << module << " +0x" << ((const char*) addr - (const char*) h) << std::dec
              << " (hilo " << GetCurrentThreadId() << ")" << std::endl;
    std::cout.flush();
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

/** Keeps the screen on (no dimming, no sleep, no screensaver) for as long as OpenMix is open, even
    when another window is in front: JUCE's own switch only holds while OpenMix is the active app. */
class KeepScreenOn
{
public:
    KeepScreenOn()
    {
       #if JUCE_MAC
        IOPMAssertionCreateWithName (kIOPMAssertionTypePreventUserIdleDisplaySleep, kIOPMAssertionLevelOn,
                                     CFSTR ("OpenMix abierto: la pantalla no se apaga"), &display);
        IOPMAssertionCreateWithName (kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
                                     CFSTR ("OpenMix abierto: el equipo no se duerme"), &system);
       #elif JUCE_WINDOWS
        SetThreadExecutionState (ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
       #endif
    }
    ~KeepScreenOn()
    {
       #if JUCE_MAC
        if (display != kIOPMNullAssertionID) IOPMAssertionRelease (display);
        if (system != kIOPMNullAssertionID) IOPMAssertionRelease (system);
       #elif JUCE_WINDOWS
        SetThreadExecutionState (ES_CONTINUOUS);
       #endif
    }
private:
   #if JUCE_MAC
    IOPMAssertionID display = kIOPMNullAssertionID, system = kIOPMNullAssertionID;
   #endif
};

class OpenMixApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override
    {
        // Headless tools may run next to the open app; the app itself stays single-instance.
        const auto cl = getCommandLineParameters();
        return cl.contains ("--snapshot") || cl.contains ("--selftest") || cl.contains ("--inspect-usb") || cl.contains ("--audio-test") || cl.contains ("--analyzer-benchmark") || cl.contains ("--make-icons") || cl.contains ("--import-check") || cl.contains ("--simulate-controllers") || cl.contains ("--simulate-library") || cl.contains ("--build-library") || cl.contains ("--update-test") || cl.contains ("--update-install-test") || cl.contains ("--dump-mapping") || cl.contains ("--grid-debug") || cl.contains ("--probe-audio") || cl.contains ("--fx-audit") || cl.contains ("--intent-check") || cl.contains ("--stems-test") || cl.contains ("--quality-test") || cl.contains ("--perf-test") || cl.contains ("--scan-computer") || cl.contains ("--gain-scan") || cl.contains ("--chain-test") || cl.contains ("--grid-scan") || cl.contains ("--grid-compare") || cl.contains ("--beatthis-check") || cl.contains ("--resolve-link") || cl.contains ("--probe-folder") || cl.contains ("--drive-download");
    }

    void initialise (const juce::String& commandLine) override
    {
        lookAndFeel = std::make_unique<om::LookAndFeel>();
        juce::LookAndFeel::setDefaultLookAndFeel (lookAndFeel.get());

        if (commandLine.contains ("--make-icons"))
        {
            // Build-time helper: macOS app icon (rounded square, Apple grid) and a transparent logo mark.
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto src = juce::ImageFileFormat::loadFrom (juce::File (args[args.indexOf ("--make-icons") + 1].unquoted()));
            const auto dir = juce::File (args[args.indexOf ("--make-icons") + 2].unquoted());
            if (src.isValid())
            {
                // Artwork: light background with a dark disc holding the mark. Find the disc.
                const auto bg = src.getPixelAt (4, 4);
                int x0 = src.getWidth(), y0 = src.getHeight(), x1 = 0, y1 = 0;
                for (int y = 0; y < src.getHeight(); ++y)
                    for (int x = 0; x < src.getWidth(); ++x)
                        if (src.getPixelAt (x, y).getBrightness() < bg.getBrightness() * 0.5f)
                        {
                            x0 = juce::jmin (x0, x); y0 = juce::jmin (y0, y); x1 = juce::jmax (x1, x); y1 = juce::jmax (y1, y);
                        }
                const float cx = (float) (x0 + x1) * 0.5f, cy = (float) (y0 + y1) * 0.5f;
                const float radius = (float) juce::jmax (x1 - x0, y1 - y0) * 0.5f + 0.5f;

                // Logo mark: the disc alone, anti-aliased edge, transparent outside.
                const int side = (int) std::ceil (radius * 2.0f) + 2;
                juce::Image mark (juce::Image::ARGB, side, side, true);
                for (int y = 0; y < side; ++y)
                    for (int x = 0; x < side; ++x)
                    {
                        const float sx = cx - radius - 1.0f + (float) x, sy = cy - radius - 1.0f + (float) y;
                        const float d = std::hypot (sx - cx, sy - cy);
                        const float a = juce::jlimit (0.0f, 1.0f, radius - d + 0.5f);
                        if (a > 0.0f)
                            mark.setPixelAt (x, y, src.getPixelAt (juce::jlimit (0, src.getWidth() - 1, (int) sx),
                                                                   juce::jlimit (0, src.getHeight() - 1, (int) sy)).withAlpha (a));
                    }
                {
                    juce::FileOutputStream os (dir.getChildFile ("logo-mark.png"));
                    os.setPosition (0); os.truncate();
                    juce::PNGImageFormat().writeImageToStream (mark, os);
                }

                // App icon (Dock): the round logo mark itself, no background plate. 1024 canvas, disc on
                // the 824 Apple grid with the standard soft shadow.
                juce::Image icon (juce::Image::ARGB, 1024, 1024, true);
                {
                    juce::Graphics g (icon);
                    const juce::Rectangle<float> body (100.0f, 100.0f, 824.0f, 824.0f);
                    juce::Path shape;
                    shape.addEllipse (body);
                    juce::DropShadow (juce::Colours::black.withAlpha (0.28f), 28, { 0, 12 }).drawForPath (g, shape);
                    g.setOpacity (1.0f);                                  // the shadow left a translucent colour set
                    g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
                    g.drawImage (mark, body);
                }
                juce::FileOutputStream os (dir.getChildFile ("AppIcon.png"));
                os.setPosition (0); os.truncate();
                juce::PNGImageFormat().writeImageToStream (icon, os);
            }
            quit();
            return;
        }

        if (commandLine.contains ("--drive-download"))      // diagnostic: one Drive file with the saved session, then open it
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto id = args[args.indexOf ("--drive-download") + 1].unquoted();
            const juce::File dest (args[args.indexOf ("--drive-download") + 2].unquoted());
            static std::unique_ptr<om::GoogleDrive> drive;
            drive = std::make_unique<om::GoogleDrive>();
            drive->download (id, dest, nullptr, [this, dest] (bool ok, juce::String err)
            {
                juce::AudioFormatManager fm;
                om::AudioEngine::registerFormats (fm);
                std::unique_ptr<juce::AudioFormatReader> rd (ok ? om::AudioEngine::openAudio (fm, dest) : nullptr);
                std::cout << "descarga " << (ok ? juce::String ("bien") : "falló: " + err) << ", " << (double) dest.getSize() / 1.0e6 << " MB, "
                          << (rd != nullptr ? rd->getFormatName() + " " + juce::String ((double) rd->lengthInSamples / rd->sampleRate, 1) + " s" : juce::String ("no se abre")) << std::endl;
                rd.reset();
                juce::MessageManager::callAsync ([this] { drive.reset(); quit(); });
            });
            return;
        }
        if (commandLine.contains ("--probe-folder"))        // diagnostic: which audio files in a folder OpenMix cannot open
        {
            const juce::File dir (commandLine.fromFirstOccurrenceOf ("--probe-folder", false, false).trim().unquoted());
            juce::AudioFormatManager fm;
            om::AudioEngine::registerFormats (fm);
            std::map<juce::String, std::pair<int, int>> byExt;      // extension → ok, failed
            for (const auto& e : juce::RangedDirectoryIterator (dir, true, "*", juce::File::findFiles))
            {
                const auto f = e.getFile();
                const auto ext = f.getFileExtension().toLowerCase();
                if (f.getFileName().startsWithChar ('.') || ! om::Library::isAudioFile (f))
                    continue;
                std::unique_ptr<juce::AudioFormatReader> rd (om::AudioEngine::openAudio (fm, f));
                const bool ok = rd != nullptr && rd->lengthInSamples > 0;
                (ok ? byExt[ext].first : byExt[ext].second)++;
                if (! ok) std::cout << "FALLA " << f.getFullPathName() << std::endl;
            }
            for (auto& [ext, n] : byExt) std::cout << ext << ": " << n.first << " bien, " << n.second << " fallan" << std::endl;
            quit();
            return;
        }
        if (commandLine.contains ("--probe-audio"))
        {
            const auto path = commandLine.fromFirstOccurrenceOf ("--probe-audio", false, false).trim().unquoted();
            juce::AudioFormatManager fm;
            om::AudioEngine::registerFormats (fm);
            const juce::File f (path);
            std::unique_ptr<juce::AudioFormatReader> rd (om::AudioEngine::openAudio (fm, f));
            std::cout << f.getFullPathName() << " existe=" << f.existsAsFile() << std::endl;
            if (rd == nullptr) std::cout << "NO SE PUDO ABRIR" << std::endl;
            else std::cout << rd->getFormatName() << " " << rd->sampleRate << " Hz, " << rd->numChannels << " canales, "
                           << (double) rd->lengthInSamples / rd->sampleRate << " s" << std::endl;
            for (auto* af : fm) std::cout << "  formato: " << af->getFormatName() << " " << af->getFileExtensions().joinIntoString (",") << std::endl;
            quit();
            return;
        }
        if (commandLine.contains ("--fx-audit"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            auto arg = [&args] (const juce::String& key) { auto i = args.indexOf (key); return i >= 0 ? args[i + 1].unquoted() : juce::String(); };
            setApplicationReturnValue (om::fxAudit (juce::File (arg ("--demo")), juce::File (arg ("--out"))));
            quit();
            return;
        }
        if (commandLine.contains ("--grid-debug"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            auto arg = [&args] (const juce::String& key) { auto i = args.indexOf (key); return i >= 0 ? args[i + 1].unquoted() : juce::String(); };
            setApplicationReturnValue (om::gridDebug (juce::File (arg ("--usb")), arg ("--grid-debug")));
            quit();
            return;
        }
        if (commandLine.contains ("--analyzer-benchmark"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            auto arg = [&args] (const juce::String& key) { auto i = args.indexOf (key); return i >= 0 ? args[i + 1].unquoted() : juce::String(); };
            setApplicationReturnValue (om::runAnalyzerBenchmark (juce::File (arg ("--usb")), juce::jmax (10, arg ("--count").getIntValue()),
                                                                  juce::File (arg ("--report"))));
            quit();
            return;
        }

        if (commandLine.contains ("--audio-test"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            auto arg = [&args] (const juce::String& key) { auto i = args.indexOf (key); return i >= 0 ? args[i + 1].unquoted() : juce::String(); };
            om::Library::setDataFolderOverride (juce::File (arg ("--data")));
            setApplicationReturnValue (om::runAudioDeviceTest (juce::File (arg ("--usb")), juce::File (arg ("--data"))));
            quit();
            return;
        }

        if (commandLine.contains ("--intent-check"))
        {
            // Diagnostics: the mapping assistant's reading of each phrase of a file (or the list of functions).
            auto args = juce::StringArray::fromTokens (commandLine, true);
            setApplicationReturnValue (om::intentCheck (juce::File (args[args.indexOf ("--intent-check") + 1].unquoted())));
            quit();
            return;
        }

        if (commandLine.contains ("--dump-mapping"))
        {
            // Diagnostics: one line per binding of a mapping file (action, deck, layer, message).
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto r = om::MappingImport::fromFile (juce::File (args[args.indexOf ("--dump-mapping") + 1].unquoted()));
            for (auto& b : r.bindings)
                std::cout << (b.action + "|" + juce::String (b.deck) + "|" + (b.shift ? "S" : "-") + "|" + juce::String ((int) b.kind)
                              + "|" + juce::String (b.channel) + "|" + juce::String (b.number) + "|" + juce::String ((int) b.encoding)
                              + (b.outputOnly ? "|luz" : "") + (b.script.isNotEmpty() ? "|" + b.script : juce::String())).toRawUTF8() << std::endl;
            std::cout << "base: " << r.basedOn.toRawUTF8() << " · cambiados: " << r.changed
                      << " · sin equivalente: " << r.untranslated.joinIntoString (", ").toRawUTF8() << std::endl;
            quit();
            return;
        }

        if (commandLine.contains ("--update-install-test"))
        {
            // Diagnostics: full self-update of THIS copy of the app (download, verify, swap, relaunch).
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto info = om::Updater::parseManifest (juce::JSON::parse (juce::File (args[args.indexOf ("--update-install-test") + 1].unquoted())));
            static om::Updater u;
            if (info) { u.setAvailable (*info); if (u.downloadNow()) { u.markReady(); u.installAndRelaunch(); return; } }
            std::cout << ("FALLA: " + u.error()).toRawUTF8() << std::endl;
            setApplicationReturnValue (1);
            quit();
            return;
        }

        if (commandLine.contains ("--update-test"))
        {
            // Diagnostics: download + verify + stage the update a manifest describes (does not install).
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto mf = juce::File (args[args.indexOf ("--update-test") + 1].unquoted());
            const auto info = om::Updater::parseManifest (juce::JSON::parse (mf));
            if (! info) { std::cout << "manifiesto invalido" << std::endl; setApplicationReturnValue (1); quit(); return; }
            om::Updater u;
            u.setAvailable (*info);
            const bool ok = u.downloadNow();
            std::cout << (ok ? "OK, version " + info->version + " preparada en " + u.stagedApp().getFullPathName() : "FALLA: " + u.error()).toRawUTF8() << std::endl;
            setApplicationReturnValue (ok ? 0 : 1);
            quit();
            return;
        }

        if (commandLine.contains ("--build-library"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto i = args.indexOf ("--build-library");
            setApplicationReturnValue (om::buildMappingLibrary (juce::File (args[i + 1].unquoted()), juce::File (args[i + 2].unquoted())));
            quit();
            return;
        }

        if (commandLine.contains ("--simulate-library"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto i = args.indexOf ("--simulate-library");
            setApplicationReturnValue (om::simulateLibrary (args[i + 1].unquoted()));
            quit();
            return;
        }

        if (commandLine.contains ("--simulate-controllers"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto i = args.indexOf ("--simulate-controllers");
            const auto path = args[i + 1].unquoted();
            // A folder of mapping files to test, or the ones installed on this computer.
            std::vector<om::MappingImport::Source> sources;
            if (juce::File::isAbsolutePath (path) && juce::File (path).isDirectory())
                for (const auto& e : juce::RangedDirectoryIterator (juce::File (path), false, "*.csv;*.xml", juce::File::findFiles))
                    sources.push_back ({ e.getFile().getFileNameWithoutExtension(), e.getFile(), e.getFile() });
            else
                sources = om::MappingImport::findInstalled();
            const auto only = juce::File::isAbsolutePath (path) ? args[i + 2].unquoted() : path;
            setApplicationReturnValue (om::simulateControllers (sources, only.startsWith ("-") ? juce::String() : only));
            quit();
            return;
        }

        if (commandLine.contains ("--import-check"))
        {
            // Diagnostics: translate every controller mapping installed by other DJ software (read-only).
            int total = 0;
            const auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto only = args[args.indexOf ("--import-check") + 1].unquoted();
            for (auto& s : om::MappingImport::findInstalled())
            {
                const auto r = om::MappingImport::convert (s);
                if (only.isNotEmpty() && ! only.startsWith ("-") && s.controller == only)
                    for (auto& b : r.bindings)
                        std::cout << ("  " + b.action + " deck " + juce::String (b.deck) + (b.shift ? " SHIFT" : "") + " · " + b.describeControl()
                                      + " enc " + juce::String ((int) b.encoding) + (b.lsbNumber >= 0 ? " lsb " + juce::String (b.lsbNumber) : juce::String())).toRawUTF8() << std::endl;
                juce::StringArray actions;
                for (auto& b : r.bindings) actions.addIfNotAlreadyThere (b.action);
                std::cout << (s.controller + " | " + juce::String ((int) r.bindings.size()) + " asignaciones, "
                              + juce::String (actions.size()) + " funciones | sin traducir: " + juce::String (r.untranslated.size())).toRawUTF8() << std::endl;
                ++total;
            }
            std::cout << "Mapeos encontrados: " << total << std::endl;
            quit();
            return;
        }

        if (commandLine.contains ("--inspect-usb"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto i = args.indexOf ("--inspect-usb");
            setApplicationReturnValue (om::inspectUsbExport (juce::File (args[i + 1].unquoted())));
            quit();
            return;
        }

        if (commandLine.contains ("--resolve-link"))          // diagnostic: where a shortened Drive link points
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            const auto link = args[args.indexOf ("--resolve-link") + 1].unquoted();
            const auto to = om::GoogleDrive::followShortLink (link);
            std::cout << to << " -> " << om::GoogleDrive::idFromAddress (to) << std::endl;
            quit();
            return;
        }

        if (commandLine.contains ("--beatthis-check"))
        {
            // <prefix>.pcm (44.1 kHz mono float), .spect, .beat, .down from the reference implementation
            const auto args = getCommandLineParameterArray();
            const auto prefix = args[args.indexOf ("--beatthis-check") + 1].unquoted();
            auto readF = [] (const juce::String& path)
            {
                juce::MemoryBlock mb;
                juce::File (path).loadFileAsData (mb);
                std::vector<float> v (mb.getSize() / 4);
                std::memcpy (v.data(), mb.getData(), v.size() * 4);
                return v;
            };
            const auto pcm = readF (prefix + ".pcm"), refS = readF (prefix + ".spect"), refB = readF (prefix + ".beat"), refD = readF (prefix + ".down");
            std::cout << "modelo: " << om::BeatThis::modelFile().getFullPathName() << " disponible " << om::BeatThis::available() << std::endl;
            juce::AudioBuffer<float> buf (1, (int) pcm.size());
            buf.copyFrom (0, 0, pcm.data(), (int) pcm.size());
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            const auto act = om::BeatThis::analyse (buf, 44100.0);
            const auto t1 = juce::Time::getMillisecondCounterHiRes();
            // spectrogram from the same 22.05 kHz path
            std::vector<float> x22 ((size_t) (pcm.size() / 2));
            const auto& sinc = om::SincResampler::get();
            for (size_t i = 0; i < x22.size(); ++i) x22[i] = sinc.interpolate (pcm.data(), (int) pcm.size(), (double) i * 2.0, 2.0);
            int frames = 0;
            const auto sp = om::BeatThis::logMel (x22.data(), (int) x22.size(), frames);
            double maxD = 0, sumD = 0, sumR = 0;
            const size_t nS = juce::jmin (sp.size(), refS.size());
            for (size_t i = 0; i < nS; ++i) { maxD = juce::jmax (maxD, (double) std::abs (sp[i] - refS[i])); sumD += std::abs (sp[i] - refS[i]); sumR += std::abs (refS[i]); }
            std::cout << "espectrograma: frames " << frames << " (ref " << refS.size() / 128 << "), dif max " << maxD << ", dif media relativa " << sumD / juce::jmax (1.0e-9, sumR) << std::endl;
            std::vector<float> b, d;
            om::BeatThis::runNetwork (refS, (int) (refS.size() / 128), b, d);
            double maxL = 0;
            for (size_t i = 0; i < juce::jmin (b.size(), refB.size()); ++i) maxL = juce::jmax (maxL, (double) std::abs (b[i] - refB[i]));
            std::cout << "red sobre el espectrograma de referencia: dif max de logits " << maxL << std::endl;
            int agree = 0, peaksRef = 0;
            auto sig = [] (float v) { return 1.0f / (1.0f + std::exp (-v)); };
            for (size_t i = 0; i < juce::jmin (act.beat.size(), refB.size()); ++i)
            {
                const bool r = sig (refB[i]) > 0.5f, m = act.beat[i] > 0.5f;
                peaksRef += r ? 1 : 0; agree += (r && m) ? 1 : 0;
            }
            std::cout << "cuadros de beat > 0,5: referencia " << peaksRef << ", coinciden " << agree << "; " << (t1 - t0) / 1000.0 << " s" << std::endl;
            quit();
            return;
        }

        if (commandLine.contains ("--grid-compare"))
        {
            const auto args = getCommandLineParameterArray();
            const int at = args.indexOf ("--grid-compare");
            setApplicationReturnValue (om::runGridCompare (juce::File (args[at + 1].unquoted()), juce::File (args[at + 2].unquoted())));
            quit();
            return;
        }
        if (commandLine.contains ("--grid-scan"))
        {
            const auto args = getCommandLineParameterArray();
            const int at = args.indexOf ("--grid-scan");
            const int count = args.size() > at + 2 ? args[at + 2].getIntValue() : 60;
            setApplicationReturnValue (om::runGridScan (juce::File (args[at + 1].unquoted()), count > 0 ? count : 60,
                                                        args.size() > at + 3 ? args[at + 3].getDoubleValue() : 0.0, args.size() > at + 4 ? args[at + 4].getDoubleValue() : 0.0));
            quit();
            return;
        }
        if (commandLine.contains ("--chain-test"))
        {
            const auto args = getCommandLineParameterArray();
            const int at = args.indexOf ("--chain-test");
            setApplicationReturnValue (om::runChainTest (juce::File (args[at + 1].unquoted())));
            quit();
            return;
        }
        if (commandLine.contains ("--gain-scan"))
        {
            const auto args = getCommandLineParameterArray();
            const int at = args.indexOf ("--gain-scan");
            const float target = args.size() > at + 2 ? args[at + 2].getFloatValue() : -9.0f;
            setApplicationReturnValue (om::runGainScan (juce::File (args[at + 1].unquoted()), target));
            quit();
            return;
        }
        if (commandLine.contains ("--scan-computer"))
        {
            const auto r = om::Performance::scan();
            std::cout << r.summary().toRawUTF8() << std::endl << "Perfil: " << om::Performance::name (r.suggested) << std::endl;
            quit();
            return;
        }
        if (commandLine.contains ("--perf-test"))
        {
            auto args = getCommandLineParameterArray();
            setApplicationReturnValue (om::runPerfTest (juce::File (args[args.indexOf ("--perf-test") + 1].unquoted()), args.contains ("--stems")));
            quit();
            return;
        }
        if (commandLine.contains ("--quality-test"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            setApplicationReturnValue (om::runQualityTest (juce::File (args[args.indexOf ("--quality-test") + 1].unquoted())));
            quit();
            return;
        }

        if (commandLine.contains ("--stems-test"))
        {
            auto args = juce::StringArray::fromTokens (commandLine, true);
            auto arg = [&args] (const juce::String& key) { auto i = args.indexOf (key); return i >= 0 ? args[i + 1].unquoted() : juce::String(); };
            setApplicationReturnValue (om::runStemsTest (juce::File (arg ("--file")), arg ("--mode") == "fast", juce::File (arg ("--out"))));
            quit();
            return;
        }

        if (commandLine.contains ("--selftest"))
        {
           #if JUCE_WINDOWS
            SetUnhandledExceptionFilter (reportCrash);
            std::set_terminate ([] { std::cout << std::endl << "CRASH: std::terminate" << std::endl; std::abort(); });
           #endif
            auto args = juce::StringArray::fromTokens (commandLine, true);
            auto arg = [&args] (const juce::String& key) { auto i = args.indexOf (key); return i >= 0 ? args[i + 1].unquoted() : juce::String(); };
            if (auto data = arg ("--data"); data.isNotEmpty())
                om::Library::setDataFolderOverride (juce::File (data));
            const int code = om::runSelfTest (juce::File (arg ("--a")), juce::File (arg ("--b")),
                                              arg ("--usb").isNotEmpty() ? juce::File (arg ("--usb")) : juce::File());
            setApplicationReturnValue (code);
            quit();
            return;
        }

        // Headless verification: render the main screen to a PNG and quit.
        if (commandLine.contains ("--snapshot"))
        {
            runSnapshot (commandLine);
            return;
        }

        mainWindow = std::make_unique<MainWindow> (getApplicationName());
        // A DJ program plays for hours without anyone touching the computer: the screen never turns off
        // (nor goes to the screensaver) while OpenMix is open.
        juce::Desktop::setScreenSaverEnabled (false);
        keepScreenOn = std::make_unique<KeepScreenOn>();
    }

    void shutdown() override
    {
        keepScreenOn = nullptr;
        mainWindow = nullptr;
        juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
        lookAndFeel = nullptr;
    }

    void systemRequestedQuit() override
    {
        // Ask first (a stray click on the red button must not end a set), then, now and then, a
        // "¿qué te pareció?" card (never blocks: any choice closes the app).
        if (mainWindow != nullptr)
            if (auto* host = dynamic_cast<ScaledHost*> (mainWindow->getContentComponent()))
            {
                juce::Component::SafePointer<ScaledHost> safe (host);
                host->main().confirmQuit ([safe]
                {
                    if (safe != nullptr && safe->main().offerFeedbackBeforeQuit ([] { quit(); }))
                        return;
                    quit();
                });
                return;
            }
        quit();
    }

    /** Holds the app and scales it as a whole on small screens: below the reference size every
        button, text, jog and waveform shrinks evenly (instead of squeezing the layout), so a
        notebook shows the same full interface — jogs included — just smaller. */
    class ScaledHost : public juce::Component
    {
    public:
        explicit ScaledHost (bool snapshot = false) : content (snapshot) { addAndMakeVisible (content); }
        MainComponent& main() { return content; }

        void resized() override
        {
            constexpr float refW = 1440.0f, refH = 880.0f, minScale = 0.72f;
            const float w = (float) getWidth(), h = (float) getHeight();
            const float scale = juce::jlimit (minScale, 1.0f, juce::jmin (w / refW, h / refH));
            content.setTransform (juce::AffineTransform::scale (scale));
            content.setBounds (0, 0, juce::roundToInt (w / scale), juce::roundToInt (h / scale));
        }

    private:
        MainComponent content;
    };

    class MainWindow : public juce::DocumentWindow
    {
    public:
        explicit MainWindow (const juce::String& name)
            : DocumentWindow (name, om::colour (om::Col::bgApp), DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar (true);
            setContentOwned (new ScaledHost(), false);
            setResizable (true, true);
            setResizeLimits (960, 560, 10000, 10000);

            // Restore the last window bounds; first run fills the screen (reference layout).
            const auto saved = stateFile().loadFileAsString();
            if (saved.isEmpty() || ! restoreWindowStateFromString (saved))
                setBounds (juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt());
            setVisible (true);
        }

        ~MainWindow() override
        {
            stateFile().replaceWithText (getWindowStateAsString());
        }

        static juce::File stateFile() { return om::Library::dataFolder().getChildFile ("window.txt"); }

        void closeButtonPressed() override { JUCEApplication::getInstance()->systemRequestedQuit(); }
    };

private:
    void runSnapshot (const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens (commandLine, true);
        auto arg = [&args] (const juce::String& key) { auto i = args.indexOf (key); return i >= 0 ? args[i + 1].unquoted() : juce::String(); };

        const auto out = juce::File (arg ("--snapshot"));
        const auto size = arg ("--size").isNotEmpty() ? arg ("--size") : juce::String ("1440x860");
        const int w = size.upToFirstOccurrenceOf ("x", false, false).getIntValue();
        const int h = size.fromFirstOccurrenceOf ("x", false, false).getIntValue();

        if (auto data = arg ("--data"); data.isNotEmpty())
            om::Library::setDataFolderOverride (juce::File (data));
        if (args.contains ("--no-devices"))
        {
            const auto none = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("openmix-no-volumes");
            none.createDirectory();
            om::DeviceMonitor::setVolumesFolderOverride (none);
        }
        snapshotHost = std::make_unique<ScaledHost> (true);
        snapshotHost->setSize (w, h);
        auto* snapshotComponent = &snapshotHost->main();
        if (auto layout = arg ("--layout"); layout.isNotEmpty())
            snapshotComponent->setViewForSnapshot (layout.getIntValue());
        if (auto fm = arg ("--fx-mode"); fm.isNotEmpty())
            snapshotComponent->setFxModeForSnapshot (fm.getIntValue());
        if (auto mv = arg ("--move-panel"); mv.isNotEmpty())          // what:target:zone (PanelId, Zone)
        {
            auto parts = juce::StringArray::fromTokens (mv, ":", "");
            if (parts.size() == 3) snapshotComponent->movePanelForSnapshot (parts[0].getIntValue(), parts[1].getIntValue(), parts[2].getIntValue());
        }
        for (int i = 0; i < args.size(); ++i)                         // kind:id:x:y:w:h:hidden (fractions)
            if (args[i] == "--move-control") snapshotComponent->moveControlForSnapshot (args[i + 1].unquoted());
        if (auto mt = arg ("--mixer-tab"); mt.isNotEmpty()) snapshotComponent->setMixerTabForSnapshot (mt.getIntValue());
        if (args.contains ("--edit-panels")) snapshotComponent->editPanelsForSnapshot();
        if (args.contains ("--edit-controls")) snapshotComponent->editControlsForSnapshot();
        const bool videoShot = args.contains ("--video");
        if (videoShot)
            snapshotComponent->showVideoForSnapshot (juce::StringArray::fromTokens (arg ("--clips"), "|", ""));
        if (auto pg = arg ("--pads"); pg.isNotEmpty())
            snapshotComponent->showPadPageForSnapshot (pg.getIntValue());
        if (auto st = arg ("--settings"); st.isNotEmpty())
        {
            snapshotComponent->showSettingsForSnapshot (st.upToFirstOccurrenceOf (":", false, false).getIntValue(),
                                                        st.fromFirstOccurrenceOf (":", false, false).getIntValue());
            if (auto q = arg ("--settings-search"); q.isNotEmpty())
                snapshotComponent->searchSettingsForSnapshot (q);
            if (st.endsWith (":wizard"))
                snapshotComponent->openMappingWizardForSnapshot();
            if (st.endsWith (":assistant"))
                snapshotComponent->openMapAssistantForSnapshot (juce::StringArray::fromTokens (arg ("--say"), "|", ""));
        }
        snapshotComponent->prepareSnapshot (juce::File (arg ("--load-a")), juce::File (arg ("--load-b")),
                                            [this, out, w, h, automixShot = args.contains ("--automix"), gridShot = args.contains ("--grid-editor"), feedbackShot = args.contains ("--feedback"), noticeShot = arg ("--notice"),
                                             videoShot, trig = arg ("--trigger"), sweep = arg ("--panel-sweep")]
        {
            if (videoShot)
            {
                // Pictures open and decode in the background: give them a moment, then take the shot.
                if (trig.isNotEmpty()) snapshotHost->main().triggerClipForSnapshot (trig.upToFirstOccurrenceOf (":", false, false).getIntValue(),
                                                                                    trig.fromFirstOccurrenceOf (":", false, false).getIntValue());
                juce::Timer::callAfterDelay (2500, [this, out, w, h]
                {
                    auto img = snapshotHost->createComponentSnapshot ({ 0, 0, w, h }, true, 2.0f);
                    out.deleteFile();
                    juce::FileOutputStream stream (out);
                    juce::PNGImageFormat().writeImageToStream (img, stream);
                    stream.flush();
                    snapshotHost = nullptr;
                    quit();
                });
                return;
            }
            if (sweep.isNotEmpty())
            {
                snapshotHost->main().panelSweepForSnapshot (juce::File (sweep));
                snapshotHost = nullptr;
                quit();
                return;
            }
            if (feedbackShot)
                snapshotHost->main().showFeedbackForSnapshot (true);
            if (noticeShot.isNotEmpty())
                snapshotHost->main().showNoticeForSnapshot (noticeShot.upToFirstOccurrenceOf (":", false, false),
                                                            noticeShot.containsChar (':') ? noticeShot.fromFirstOccurrenceOf (":", false, false).getDoubleValue() : 1.2);
            if (automixShot)
            {
                snapshotHost->main().showAutoMixForSnapshot();
            }
            std::unique_ptr<juce::Component> gridEd;
            if (gridShot) { gridEd = snapshotHost->main().gridEditorForSnapshot(); }
            auto img = gridEd != nullptr ? gridEd->createComponentSnapshot (gridEd->getLocalBounds(), true, 2.0f)
                                         : snapshotHost->createComponentSnapshot ({ 0, 0, w, h }, true, 2.0f);
            out.deleteFile();
            juce::FileOutputStream stream (out);
            juce::PNGImageFormat().writeImageToStream (img, stream);
            stream.flush();
            snapshotHost = nullptr;
            quit();
        }, arg ("--device-playlist"));
    }

    std::unique_ptr<om::LookAndFeel> lookAndFeel;
    std::unique_ptr<MainWindow> mainWindow;
    std::unique_ptr<KeepScreenOn> keepScreenOn;
    std::unique_ptr<ScaledHost> snapshotHost;
};

START_JUCE_APPLICATION (OpenMixApplication)
