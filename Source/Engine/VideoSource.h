#pragma once

#include <juce_graphics/juce_graphics.h>
#include <functional>

namespace om
{

/** The picture of a video file, kept in step with a deck.

    A worker thread of its own reads the deck's position (any time function), decodes the video
    stream with FFmpeg ahead of it and publishes the frame that belongs to that moment: playing,
    pitched, looping, scratching backwards or jumping to a cue. Frames are scaled once to at most
    the output size, ready to draw. The FFmpeg libraries are loaded at run time (LGPL, decoders and
    the scaler only); without them, or for a file without a picture (an MP3's cover is not a video),
    `open` returns nullptr and the deck simply has no video. */
class VideoSource
{
public:
    using Clock = std::function<double()>;     // seconds into the track, the deck's playhead

    /** FFmpeg with the video decoders and the scaler is next to OpenMix. */
    static bool available();
    /** Does the file have a real video stream? (Reads the headers only.) */
    static bool hasVideo (const juce::File&);

    /** nullptr if the file has no video stream or it cannot be decoded. Frames come out no larger
        than maxWidth × maxHeight, keeping their shape. Starts decoding at once. */
    static std::unique_ptr<VideoSource> open (const juce::File&, Clock, int maxWidth = 1920, int maxHeight = 1080);

    /** The first picture of a file (pads), no larger than the size given. Empty if it has none. Blocks. */
    static juce::Image thumbnail (const juce::File&, int maxWidth, int maxHeight);

    ~VideoSource();

    /** The frame for the deck's current position (an empty Image until the first one is ready).
        Any thread; cheap (shares the pixels). */
    juce::Image frame() const;
    /** Frames published so far: tells a viewer whether anything changed since it last looked. */
    juce::uint32 frameCount() const noexcept;

    int width() const noexcept;
    int height() const noexcept;
    double duration() const noexcept;
    juce::File file() const;
    bool hasAlpha() const noexcept;               // the picture has transparent parts (premultiplied)

    struct Impl;
private:
    explicit VideoSource (std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl;
};

} // namespace om
