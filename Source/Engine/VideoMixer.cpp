#include "VideoMixer.h"
#include "../UI/Theme/Theme.h"

namespace om
{

namespace
{
    double nowMs() { return juce::Time::getMillisecondCounterHiRes(); }

    // Where a picture sits on the canvas: centred, whole (letterbox / pillarbox around it).
    struct Placed
    {
        const juce::Image::BitmapData* src = nullptr;
        int x = 0, y = 0, w = 0, h = 0;
    };

    Placed place (const juce::Image::BitmapData& bd, int canvasW, int canvasH)
    {
        return { &bd, (canvasW - bd.width) / 2, (canvasH - bd.height) / 2, bd.width, bd.height };
    }

    inline int lerp8 (int d, int s, int o256) { return d + (((s - d) * o256) >> 8); }

    /** A deck: opaque (outside the picture is black), `opacity` over what is there, only columns
        [x0, x1) and, with slats, the first `fill` part of each one. */
    void drawDeck (juce::Image::BitmapData& dst, const Placed* pic, float opacity, int x0, int x1, int slats = 0, float fill = 1.0f)
    {
        const int o = juce::jlimit (0, 256, juce::roundToInt (opacity * 256.0f));
        if (o == 0 || x1 <= x0) return;
        const int W = dst.width, H = dst.height;
        const int slatW = slats > 0 ? juce::jmax (1, W / slats) : 0;
        const int open = slats > 0 ? juce::roundToInt ((float) slatW * fill) : 0;
        for (int y = 0; y < H; ++y)
        {
            auto* d = dst.getLinePointer (y);
            const uint8_t* srow = nullptr;
            if (pic != nullptr && y >= pic->y && y < pic->y + pic->h) srow = pic->src->getLinePointer (y - pic->y);
            for (int x = x0; x < x1; ++x)
            {
                if (slats > 0 && (x % slatW) >= open) continue;
                int b = 0, g = 0, r = 0;
                if (srow != nullptr && x >= pic->x && x < pic->x + pic->w)
                {
                    const auto* s = srow + (x - pic->x) * 4;
                    b = s[0]; g = s[1]; r = s[2];
                }
                auto* p = d + x * 4;
                if (o >= 256) { p[0] = (uint8_t) b; p[1] = (uint8_t) g; p[2] = (uint8_t) r; }
                else { p[0] = (uint8_t) lerp8 (p[0], b, o); p[1] = (uint8_t) lerp8 (p[1], g, o); p[2] = (uint8_t) lerp8 (p[2], r, o); }
            }
        }
    }

    /** A clip layer: only where the picture is, with its blend mode. Source pixels are premultiplied. */
    void blendLayer (juce::Image::BitmapData& dst, const Placed& pic, int mode, float opacity)
    {
        const int o = juce::jlimit (0, 256, juce::roundToInt (opacity * 256.0f));
        if (o == 0) return;
        const int y0 = juce::jmax (0, pic.y), y1 = juce::jmin (dst.height, pic.y + pic.h);
        const int x0 = juce::jmax (0, pic.x), x1 = juce::jmin (dst.width, pic.x + pic.w);
        for (int y = y0; y < y1; ++y)
        {
            auto* drow = dst.getLinePointer (y);
            const auto* srow = pic.src->getLinePointer (y - pic.y);
            for (int x = x0; x < x1; ++x)
            {
                auto* d = drow + x * 4;
                const auto* s = srow + (x - pic.x) * 4;
                int sa = s[3];
                int sc[3] = { s[0], s[1], s[2] };
                if (mode == VideoMixer::lumaKey)
                {
                    // Dark parts become transparent: overlays made on black.
                    const int luma = (sc[0] * 29 + sc[1] * 150 + sc[2] * 77) >> 8;
                    const int k = juce::jlimit (0, 255, (luma - 16) * 255 / 64);
                    for (auto& c : sc) c = c * k / 255;
                    sa = sa * k / 255;
                }
                if (sa == 0 && mode != VideoMixer::add && mode != VideoMixer::screen && mode != VideoMixer::difference) continue;
                for (int c = 0; c < 3; ++c)
                {
                    const int dv = d[c], sv = sc[c];
                    int t;
                    switch (mode)
                    {
                        case VideoMixer::add:        d[c] = (uint8_t) juce::jmin (255, dv + ((sv * o) >> 8)); continue;
                        case VideoMixer::screen:     { const int s2 = (sv * o) >> 8; d[c] = (uint8_t) (dv + s2 - dv * s2 / 255); continue; }
                        case VideoMixer::multiply:   t = dv * sv / 255 + dv * (255 - sa) / 255; break;
                        case VideoMixer::lighten:    t = juce::jmax (dv, sv + dv * (255 - sa) / 255); break;
                        case VideoMixer::darken:     t = juce::jmin (dv, sv + dv * (255 - sa) / 255); break;
                        case VideoMixer::difference: t = std::abs (dv - sv); break;
                        default:                     t = sv + dv * (255 - sa) / 255; break;   // normal, luma key
                    }
                    d[c] = (uint8_t) juce::jlimit (0, 255, lerp8 (dv, t, o));
                }
            }
        }
    }
}

//==============================================================================
double VideoMixer::ClipClock::elapsed() const
{
    const double start = startMs.load();
    return start <= 0.0 ? 0.0 : (nowMs() - start) * 0.001 * speed.load();
}

double VideoMixer::ClipClock::now() const
{
    const double len = length.load();
    if (len <= 0.05) return 0.0;                         // a picture, or not known yet
    const double e = elapsed();
    return playMode.load() == once ? juce::jmin (e, len - 0.001) : std::fmod (e, len);
}

//==============================================================================
VideoMixer::VideoMixer (AudioEngine& e) : juce::Thread ("OpenMix video mix"), engine (e)
{
    startTimerHz (30);
    startThread();
}

VideoMixer::~VideoMixer()
{
    stopTimer();
    stopThread (3000);
    opener.removeAllJobs (true, 10000);
}

juce::StringArray VideoMixer::clipExtensions()
{
    return { "mp4", "m4v", "mov", "qt", "avi", "mkv", "webm", "wmv", "flv", "mpg", "mpeg", "ts", "mts", "m2ts",
             "vob", "3gp", "ogv", "gif", "png", "jpg", "jpeg", "bmp", "webp", "tif", "tiff" };
}

juce::StringArray VideoMixer::transitionNames()  { return { "Fundido", "Corte", "Barrido", "Persiana", "A negro" }; }
juce::StringArray VideoMixer::blendNames()       { return { "Normal", "Sumar", "Pantalla", "Multiplicar", "Aclarar", "Oscurecer", "Diferencia", "Llave de luma" }; }
juce::StringArray VideoMixer::afterNames()       { return { "Seguir igual", "Siguiente pad", "Pad anterior", "Pad al azar" }; }

void VideoMixer::setActive (bool a)
{
    if (active == a) return;
    active = a;
    if (! active)
        for (int l = 0; l < numLayers; ++l) stopLayer (l);
    timerCallback();
}

void VideoMixer::setCanvasSize (int w, int h)
{
    w = juce::jlimit (320, 3840, w) & ~1;
    h = juce::jlimit (180, 2160, h) & ~1;
    if (w == canvasW.load() && h == canvasH.load()) return;
    canvasW = w; canvasH = h;
    // Pictures are scaled once, to the canvas: open them again at the new size.
    for (auto& f : wanted) f = juce::File();
    for (auto& t : titleFor) t = nullptr;
    for (int l = 0; l < numLayers; ++l)
        if (const int p = layerState[(size_t) l].pad; p >= 0) trigger (l, p);
    timerCallback();
}

//==============================================================================
void VideoMixer::refreshTitleCard (int d)
{
    auto track = engine.deck (d).getTrack();
    titleFor[(size_t) d] = track.get();
    if (track == nullptr || sources[(size_t) d] != nullptr || opening[(size_t) d] || ! titles.load())
    {
        titleCards[(size_t) d] = {};
        return;
    }
    const int W = canvasW.load(), H = canvasH.load();
    juce::Image img (juce::Image::ARGB, W, H, true, juce::SoftwareImageType());
    juce::Graphics g (img);
    const auto area = img.getBounds().toFloat();
    const auto colour = Theme::get().deckColour (d);
    g.setGradientFill (juce::ColourGradient (colour.withMultipliedBrightness (0.35f).withAlpha (1.0f), area.getTopLeft(),
                                             juce::Colour (0xff0b0b10), area.getBottomRight(), false));
    g.fillRect (area);
    auto text = area.reduced (area.getWidth() * 0.06f, (float) H * 0.1f);
    const auto title = track->meta.title.isNotEmpty() ? track->meta.title : track->file.getFileNameWithoutExtension();
    g.setColour (juce::Colours::white);
    g.setFont (juce::FontOptions ((float) H * 0.11f, juce::Font::bold));
    g.drawFittedText (title, text.removeFromTop (text.getHeight() * 0.62f).toNearestInt(), juce::Justification::centredBottom, 2, 0.8f);
    g.setColour (juce::Colours::white.withAlpha (0.7f));
    g.setFont (juce::FontOptions ((float) H * 0.07f));
    g.drawFittedText (track->meta.artist, text.withTrimmedTop ((float) H * 0.02f).toNearestInt(), juce::Justification::centredTop, 1, 0.8f);
    titleCards[(size_t) d] = img;
}

void VideoMixer::publishPictures()
{
    Pictures p;
    p.decks = sources;
    p.titles = titleCards;
    for (int l = 0; l < numLayers; ++l) p.clips[(size_t) l] = layerState[(size_t) l].source;
    const juce::SpinLock::ScopedLockType sl (picLock);
    pictures = std::move (p);
}

void VideoMixer::timerCallback()
{
    bool clipsChanged = false;
    const int W = canvasW.load(), H = canvasH.load();

    for (int d = 0; d < AudioEngine::numDecks; ++d)
    {
        auto track = engine.deck (d).getTrack();
        juce::File file;
        if (active && track != nullptr) file = track->file;
        if (file != wanted[(size_t) d])
        {
            wanted[(size_t) d] = file;
            const int gen = ++generation[(size_t) d];
            sources[(size_t) d].reset();
            opening[(size_t) d] = file != juce::File();
            if (opening[(size_t) d])
                opener.addJob ([this, d, gen, file, W, H]
                {
                    std::shared_ptr<VideoSource> src = VideoSource::open (file, [this, d] { return engine.deck (d).getPosition(); }, W, H);
                    const juce::ScopedLock sl (resultsLock);
                    results.push_back ({ d, -1, -1, gen, std::move (src), {} });
                });
            refreshTitleCard (d);
        }
        else if (active && titleFor[(size_t) d] != track.get())
            refreshTitleCard (d);                       // same file loaded again, or new tags
        else if (active && track != nullptr && ! opening[(size_t) d] && sources[(size_t) d] == nullptr
                 && titleCards[(size_t) d].isValid() != titles.load())
            refreshTitleCard (d);
    }

    std::vector<Result> done;
    {
        const juce::ScopedLock sl (resultsLock);
        done.swap (results);
    }
    for (auto& r : done)
    {
        if (r.deck >= 0)
        {
            if (r.generation != generation[(size_t) r.deck]) continue;
            sources[(size_t) r.deck] = std::move (r.source);
            opening[(size_t) r.deck] = false;
            refreshTitleCard (r.deck);
        }
        else if (r.generation < 0)                      // a pad's thumbnail
        {
            auto& c = clips[(size_t) r.layer][(size_t) r.pad];
            c.thumb = r.thumb;
            clipsChanged = true;
        }
        else
        {
            auto& st = layerState[(size_t) r.layer];
            if (r.generation != st.generation) continue;
            st.loading = false;
            clipsChanged = true;
            if (r.source == nullptr) { st.pad = -1; st.source.reset(); st.clock.reset(); continue; }
            st.source = std::move (r.source);
        }
    }

    // Clips: tempo, end of each pass, autopilot.
    const auto l = layers();
    int tempoDeck = l.right >= 0 && l.mix > 0.5f ? l.right : l.left;
    const double bpm = tempoDeck >= 0 ? engine.deck (tempoDeck).getEffectiveBpm() : 0.0;
    for (int layer = 0; layer < numLayers; ++layer)
    {
        auto& st = layerState[(size_t) layer];
        if (st.source == nullptr || st.clock == nullptr || st.pad < 0) continue;
        const auto& c = clips[(size_t) layer][(size_t) st.pad];
        const double len = st.clock->length.load();
        if (len <= 0.05) continue;
        st.clock->speed = c.beats > 0 && bpm > 20.0 ? len / (c.beats * 60.0 / bpm) : 1.0;
        const auto passes = (juce::int64) std::floor (st.clock->elapsed() / len);
        if (passes <= st.passes) continue;
        st.passes = passes;
        int nextPad = -1;
        if (c.after != stay)
        {
            juce::Array<int> loaded;
            for (int p = 0; p < numPads; ++p) if (! clips[(size_t) layer][(size_t) p].empty()) loaded.add (p);
            const int at = loaded.indexOf (st.pad);
            if (c.after == next)          nextPad = loaded[(at + 1) % loaded.size()];
            else if (c.after == previous) nextPad = loaded[(at - 1 + loaded.size()) % loaded.size()];
            else if (loaded.size() > 1)   { do nextPad = loaded[rng.nextInt (loaded.size())]; while (nextPad == st.pad); }
            else                          nextPad = st.pad;
        }
        if (nextPad >= 0)              trigger (layer, nextPad);
        else if (c.playMode == once)   stopLayer (layer);
        clipsChanged = true;
    }

    publishPictures();
    if (clipsChanged && onClipsChanged) onClipsChanged();
}

//==============================================================================
void VideoMixer::loadClip (int layer, int pad, const juce::File& file)
{
    if (! juce::isPositiveAndBelow (layer, numLayers) || ! juce::isPositiveAndBelow (pad, numPads)) return;
    auto& c = clips[(size_t) layer][(size_t) pad];
    c.file = file;
    c.thumb = {};
    opener.addJob ([this, layer, pad, file]
    {
        auto thumb = VideoSource::thumbnail (file, 192, 108);
        const juce::ScopedLock sl (resultsLock);
        results.push_back ({ -1, layer, pad, -1, nullptr, thumb });
    });
    if (onClipsChanged) onClipsChanged();
}

void VideoMixer::setClipOptions (int layer, int pad, int playMode, int after, int beats)
{
    if (! juce::isPositiveAndBelow (layer, numLayers) || ! juce::isPositiveAndBelow (pad, numPads)) return;
    auto& c = clips[(size_t) layer][(size_t) pad];
    c.playMode = juce::jlimit (0, 1, playMode);
    c.after = juce::jlimit (0, 3, after);
    c.beats = juce::jlimit (0, 128, beats);
    auto& st = layerState[(size_t) layer];
    if (st.pad == pad && st.clock != nullptr) st.clock->playMode = c.playMode;
    if (onClipsChanged) onClipsChanged();
}

void VideoMixer::clearClip (int layer, int pad)
{
    if (! juce::isPositiveAndBelow (layer, numLayers) || ! juce::isPositiveAndBelow (pad, numPads)) return;
    if (layerState[(size_t) layer].pad == pad) stopLayer (layer);
    clips[(size_t) layer][(size_t) pad] = {};
    if (onClipsChanged) onClipsChanged();
}

void VideoMixer::trigger (int layer, int pad)
{
    if (! juce::isPositiveAndBelow (layer, numLayers) || ! juce::isPositiveAndBelow (pad, numPads)) return;
    const auto& c = clips[(size_t) layer][(size_t) pad];
    if (c.empty() || ! active) return;

    auto& st = layerState[(size_t) layer];
    st.pad = pad;
    st.loading = true;
    st.passes = 0;
    const int gen = ++st.generation;
    auto clock = std::make_shared<ClipClock>();
    clock->playMode = c.playMode;
    const auto file = c.file;
    const int W = canvasW.load(), H = canvasH.load();
    // The clip playing now stays on screen until the new one has its first picture.
    opener.addJob ([this, layer, pad, gen, file, clock, W, H]
    {
        std::shared_ptr<VideoSource> src = VideoSource::open (file, [clock] { return clock->now(); }, W, H);
        if (src != nullptr)
        {
            clock->length = src->duration();
            for (int i = 0; i < 200 && src->frameCount() == 0; ++i) juce::Thread::sleep (2);   // first picture ready
            clock->startMs = nowMs();
        }
        const juce::ScopedLock sl (resultsLock);
        results.push_back ({ -1, layer, pad, gen, std::move (src), {} });
    });
    st.clock = clock;
    if (onClipsChanged) onClipsChanged();
}

void VideoMixer::stopLayer (int layer)
{
    if (! juce::isPositiveAndBelow (layer, numLayers)) return;
    auto& st = layerState[(size_t) layer];
    ++st.generation;
    st.pad = -1;
    st.loading = false;
    st.source.reset();
    st.clock.reset();
    publishPictures();
    if (onClipsChanged) onClipsChanged();
}

//==============================================================================
VideoMixer::Layers VideoMixer::layers() const
{
    std::array<bool, AudioEngine::numDecks> loaded {};
    {
        const juce::SpinLock::ScopedLockType sl (picLock);
        for (int d = 0; d < AudioEngine::numDecks; ++d)
            loaded[(size_t) d] = pictures.decks[(size_t) d] != nullptr || pictures.titles[(size_t) d].isValid();
    }

    // The two decks on screen, mixed by the crossfader position: the audio one when linked (whatever
    // the channels' A / THRU / B and the curve), the video one otherwise.
    Layers l;
    l.left = engine.visibleDeck (0);
    l.right = engine.visibleDeck (1);
    if (! loaded[(size_t) l.left]) l.left = -1;
    if (! loaded[(size_t) l.right]) l.right = -1;
    const float xf = linked() ? engine.crossfader.load() : engine.videoCrossfader.load();
    l.mix = juce::jlimit (0.0f, 1.0f, (xf + 1.0f) * 0.5f);
    return l;
}

bool VideoMixer::hasVideo (int deck) const  { return juce::isPositiveAndBelow (deck, AudioEngine::numDecks) && sources[(size_t) deck] != nullptr; }
bool VideoMixer::isOpening (int deck) const { return juce::isPositiveAndBelow (deck, AudioEngine::numDecks) && opening[(size_t) deck]; }

void VideoMixer::paintDeck (juce::Graphics& g, juce::Rectangle<float> area, int deck) const
{
    g.setColour (juce::Colours::black);
    g.fillRect (area);
    if (! juce::isPositiveAndBelow (deck, AudioEngine::numDecks)) return;
    juce::Image img = sources[(size_t) deck] != nullptr ? sources[(size_t) deck]->frame() : titleCards[(size_t) deck];
    if (! img.isValid()) return;
    g.setImageResamplingQuality (juce::Graphics::lowResamplingQuality);
    g.drawImage (img, juce::RectanglePlacement (juce::RectanglePlacement::centred).appliedTo (img.getBounds().toFloat(), area));
}

juce::Image VideoMixer::frame() const
{
    const juce::SpinLock::ScopedLockType sl (frameLock);
    return published;
}

//==============================================================================
void VideoMixer::run()
{
    while (! threadShouldExit())
    {
        const double start = nowMs();
        if (active) compose();
        wait (juce::jmax (2, 16 - (int) (nowMs() - start)));      // about 60 pictures per second
    }
}

void VideoMixer::compose()
{
    const int W = canvasW.load(), H = canvasH.load();
    if (! pool[0].isValid() || pool[0].getWidth() != W || pool[0].getHeight() != H)
        for (auto& img : pool) img = juce::Image (juce::Image::ARGB, W, H, true, juce::NativeImageType());
    juce::Image* target = nullptr;
    for (auto& img : pool)
        if (img.getReferenceCount() == 1) { target = &img; break; }
    if (target == nullptr) return;

    Pictures p;
    {
        const juce::SpinLock::ScopedLockType sl (picLock);
        p = pictures;
    }
    auto deckImage = [&p] (int d) -> juce::Image
    {
        if (d < 0) return {};
        if (p.decks[(size_t) d] != nullptr) return p.decks[(size_t) d]->frame();
        return p.titles[(size_t) d];
    };

    const auto l = layers();
    const auto imgL = deckImage (l.left), imgR = deckImage (l.right);
    std::array<juce::Image, numLayers> clipImg;
    for (int i = 0; i < numLayers; ++i)
        if (p.clips[(size_t) i] != nullptr) clipImg[(size_t) i] = p.clips[(size_t) i]->frame();

    blackLevel += juce::jlimit (-0.04f, 0.04f, (blackout.load() ? 1.0f : 0.0f) - blackLevel);   // about half a second

    juce::Image::BitmapData dst (*target, juce::Image::BitmapData::writeOnly);
    for (int y = 0; y < H; ++y)
    {
        auto* row = reinterpret_cast<juce::uint32*> (dst.getLinePointer (y));
        std::fill (row, row + W, 0xff000000u);
    }

    std::optional<juce::Image::BitmapData> bdL, bdR;
    Placed pl, pr;
    if (imgL.isValid()) { bdL.emplace (imgL, juce::Image::BitmapData::readOnly); pl = place (*bdL, W, H); }
    if (imgR.isValid()) { bdR.emplace (imgR, juce::Image::BitmapData::readOnly); pr = place (*bdR, W, H); }
    const Placed* L = bdL ? &pl : nullptr;
    const Placed* R = bdR ? &pr : nullptr;
    const float m = l.right < 0 ? 0.0f : l.left < 0 ? 1.0f : l.mix;

    if (l.left >= 0 || l.right >= 0)
    {
        if (m <= 0.001f)       drawDeck (dst, L, 1.0f, 0, W);
        else if (m >= 0.999f)  drawDeck (dst, R, 1.0f, 0, W);
        else switch (transition.load())
        {
            case cut:    drawDeck (dst, m < 0.5f ? L : R, 1.0f, 0, W); break;
            case wipe:   drawDeck (dst, L, 1.0f, 0, W); drawDeck (dst, R, 1.0f, juce::roundToInt ((float) W * (1.0f - m)), W); break;
            case blinds: drawDeck (dst, L, 1.0f, 0, W); drawDeck (dst, R, 1.0f, 0, W, 10, m); break;
            case dip:    drawDeck (dst, m < 0.5f ? L : R, m < 0.5f ? 1.0f - 2.0f * m : 2.0f * m - 1.0f, 0, W); break;
            default:     drawDeck (dst, L, 1.0f, 0, W); drawDeck (dst, R, m, 0, W); break;
        }
    }

    for (int i = 0; i < numLayers; ++i)
        if (clipImg[(size_t) i].isValid())
        {
            const juce::Image::BitmapData bd (clipImg[(size_t) i], juce::Image::BitmapData::readOnly);
            blendLayer (dst, place (bd, W, H), layerBlend[(size_t) i].load(), layerOpacity[(size_t) i].load());
        }

    if (blackLevel > 0.001f)
    {
        const int keep = juce::roundToInt ((1.0f - blackLevel) * 256.0f);
        for (int y = 0; y < H; ++y)
        {
            auto* row = dst.getLinePointer (y);
            for (int x = 0; x < W * 4; x += 4)
                for (int c = 0; c < 3; ++c) row[x + c] = (uint8_t) ((row[x + c] * keep) >> 8);
        }
    }

    const juce::SpinLock::ScopedLockType sl (frameLock);
    published = *target;
    ++composed;
}

void VideoMixer::blendForTest (juce::Image& dst, const juce::Image& src, int mode, float opacity)
{
    juce::Image::BitmapData d (dst, juce::Image::BitmapData::readWrite);
    const juce::Image::BitmapData s (src, juce::Image::BitmapData::readOnly);
    blendLayer (d, place (s, d.width, d.height), mode, opacity);
}

//==============================================================================
juce::var VideoMixer::saveState() const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("crossfader", xfTarget.load());
    o->setProperty ("transition", transition.load());
    o->setProperty ("titles", titles.load());
    o->setProperty ("width", canvasW.load());
    o->setProperty ("height", canvasH.load());
    juce::Array<juce::var> layersVar;
    for (int l = 0; l < numLayers; ++l)
    {
        auto* lo = new juce::DynamicObject();
        lo->setProperty ("blend", layerBlend[(size_t) l].load());
        lo->setProperty ("opacity", layerOpacity[(size_t) l].load());
        juce::Array<juce::var> pads;
        for (const auto& c : clips[(size_t) l])
        {
            auto* po = new juce::DynamicObject();
            po->setProperty ("file", c.file.getFullPathName());
            po->setProperty ("play", c.playMode);
            po->setProperty ("after", c.after);
            po->setProperty ("beats", c.beats);
            pads.add (juce::var (po));
        }
        lo->setProperty ("pads", pads);
        layersVar.add (juce::var (lo));
    }
    o->setProperty ("layers", layersVar);
    return juce::var (o);
}

void VideoMixer::loadState (const juce::var& v)
{
    if (! v.isObject()) return;
    xfTarget = juce::jlimit (0, 2, (int) v.getProperty ("crossfader", (int) AudioEngine::XfTarget::link));
    transition = juce::jlimit (0, numTransitions - 1, (int) v.getProperty ("transition", 0));
    titles = (bool) v.getProperty ("titles", true);
    setCanvasSize ((int) v.getProperty ("width", 1280), (int) v.getProperty ("height", 720));
    if (const auto* ls = v.getProperty ("layers", {}).getArray())
        for (int l = 0; l < juce::jmin (numLayers, ls->size()); ++l)
        {
            const auto& lv = ls->getReference (l);
            layerBlend[(size_t) l] = juce::jlimit (0, numBlends - 1, (int) lv.getProperty ("blend", l == 0 ? normal : screen));
            layerOpacity[(size_t) l] = juce::jlimit (0.0f, 1.0f, (float) (double) lv.getProperty ("opacity", 1.0));
            if (const auto* pads = lv.getProperty ("pads", {}).getArray())
                for (int p = 0; p < juce::jmin (numPads, pads->size()); ++p)
                {
                    const auto& pv = pads->getReference (p);
                    const juce::String path = pv.getProperty ("file", "").toString();
                    if (path.isEmpty() || ! juce::File::isAbsolutePath (path)) continue;
                    loadClip (l, p, juce::File (path));
                    setClipOptions (l, p, pv.getProperty ("play", 0), pv.getProperty ("after", 0), pv.getProperty ("beats", 0));
                }
        }
}

} // namespace om
