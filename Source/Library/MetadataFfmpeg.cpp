#include "MetadataReader.h"
#include "../Engine/FfmpegDecoder.h"

namespace om::Metadata
{

void fillFromFfmpeg (const juce::File& file, FileTags& tags)
{
    // Only when the system readers left the essentials empty: FFmpeg opens the file without decoding it.
    if (tags.durationSeconds > 0.0 && tags.title.isNotEmpty()) return;
    FfmpegDecoder::Tags t;
    if (! FfmpegDecoder::readTags (file, t)) return;
    if (tags.title.isEmpty())   tags.title = t.title;
    if (tags.artist.isEmpty())  tags.artist = t.artist;
    if (tags.album.isEmpty())   tags.album = t.album;
    if (tags.genre.isEmpty())   tags.genre = t.genre;
    if (tags.comment.isEmpty()) tags.comment = t.comment;
    if (tags.key.isEmpty())     tags.key = t.key;
    if (tags.bpm <= 0.0)        tags.bpm = t.bpm;
    if (tags.durationSeconds <= 0.0) tags.durationSeconds = t.seconds;
}

} // namespace om::Metadata
