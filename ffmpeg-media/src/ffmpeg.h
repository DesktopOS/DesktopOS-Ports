// What the extension's parts share: FFmpeg's headers, the mapping between FFmpeg's codecs and the
// names DesktopOS's <media/streams.h> gives them, and the reader and decoders main.cpp provides.
// See ../README.md.
#pragma once
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#include <media/extension.h>
#include <memory>
#include <string_view>

namespace ffmpeg_media {

using desktop::media::AudioDecoder;
using desktop::media::Codec;
using desktop::media::Color;
using desktop::media::Container;
using desktop::media::Source;
using desktop::media::Track;
using desktop::media::VideoDecoder;

// The engine's times are microseconds.
inline constexpr AVRational kMicroseconds{1, 1000000};

// The system's name for a stream's codec, or kUnknown for one it has none for.
Codec codecOf(const AVCodecParameters &parameters);

// A track as <media/streams.h> describes one, from a stream FFmpeg read: its codec, sizes, rates,
// tag and configuration in the system's conventions.
void describe(const AVStream &stream, Track &track);

// What samples are, from what FFmpeg says of a stream's or a frame's, the last two null where it says
// nothing of them.
Color colorOf(AVColorPrimaries primaries, AVColorTransferCharacteristic transfer,
              AVColorSpace matrix, bool fullRange, const AVContentLightMetadata *light,
              const AVMasteringDisplayMetadata *mastering);

// Configures a decoder's context for `track`, as describe() and the system's own readers describe
// them; the decoder, or null for a codec this has none for.
const AVCodec *configure(AVCodecContext &context, const Track &track);

// The reader of the container `source` holds, `type` being what DesktopOS's media::identify named it.
std::unique_ptr<Container> openContainer(std::shared_ptr<Source> source, std::string_view type);

std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads);
std::unique_ptr<AudioDecoder> openAudio(const Track &track);
} // namespace ffmpeg_media
